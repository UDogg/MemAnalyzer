/* ============================================================
 * mem_engine.c  —  MemAnalyzer Introspection Engine v2
 *
 * Three sub-systems:
 *   1. Lightweight stats  — _stats struct, track_alloc/track_free,
 *                           _report() destructor
 *   2. Size-tracking table — hashed ptr→size map
 *   3. Full shadow heap   — canary guards, hash table, JSON reporter
 *                           (canaries, quarantine, JSON)
 *
 * interpose.c routes every allocator call in the process here.
 * ============================================================ */

#define _GNU_SOURCE
#include "mem_engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>
#include <execinfo.h>
#include <dirent.h>
#include <dlfcn.h>
#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>

extern void __libc_free(void*);

__thread int engine_busy = 0;

static uint64_t  _now_us(void);
static int       _lookup_size(void* ptr, size_t* size);

/* ═══════════════════════════════════════════════════════════
 * SECTION 1 — MINIMAL STATS STRUCT + TERMINAL REPORTER
 *
 * From project spec: "mem_engine.c — Minimal heap tracker."
 *
 * _stats is the always-on aggregate counter. _report() fires
 * via __attribute__((destructor)) at exit — it prints to stderr
 * even if the JSON reporter or engine_shutdown() never runs.
 * ═══════════════════════════════════════════════════════════ */
static struct {
    size_t total_alloc;
    size_t total_free;
    size_t current;
    size_t peak;
    size_t alloc_count;
    size_t free_count;
} _stats;

/* Priority 101 runs after the program's own destructors. */
static int _quiet = 0;              /* set in forked children */

__attribute__((destructor(101)))
static void _report(void) {
    if (_quiet) return;
    fprintf(stderr,
        "\n[MemTracker] Summary\n"
        "  Allocations : %zu (%zu bytes)\n"
        "  Frees       : %zu (%zu bytes)\n"
        "  Peak heap   : %zu bytes\n"
        "  Leaked      : %zu bytes (%zu blocks)\n",
        _stats.alloc_count, _stats.total_alloc,
        _stats.free_count,  _stats.total_free,
        _stats.peak,
        _stats.current, _stats.alloc_count - _stats.free_count);
}

/* ═══════════════════════════════════════════════════════════
 * SECTION 2 — SIZE-TRACKING TABLE
 *
 * From project spec: "tiny tracker" addition.
 *
 * free() doesn't receive a size argument.
 * We store every live ptr→size pair here so track_free()
 * can recover it and keep _stats.current accurate.
 * ═══════════════════════════════════════════════════════════ */
#define TABLE_SLOTS (1u << 18)         /* power of 2 */

/* Open addressing with linear probing. */
static struct { void* ptr; size_t size; } _table[TABLE_SLOTS];
static size_t _table_n = 0;
static pthread_mutex_t _table_lock = PTHREAD_MUTEX_INITIALIZER;

static size_t _slot(const void* ptr) {
    return (size_t)(((uintptr_t)ptr >> 4) * 0x9E3779B97F4A7C15ULL >> 32)
           & (TABLE_SLOTS - 1);
}

static void _table_insert(void* ptr, size_t size) {
    if (_table_n >= TABLE_SLOTS / 4 * 3) return;
    size_t i = _slot(ptr);
    while (_table[i].ptr) i = (i + 1) & (TABLE_SLOTS - 1);
    _table[i].ptr  = ptr;
    _table[i].size = size;
    _table_n++;
}

/* Remove ptr and report its size. 0 = not found. */
static int _lookup_size(void* ptr, size_t* size) {
    size_t i = _slot(ptr);
    while (_table[i].ptr != ptr) {
        if (!_table[i].ptr) return 0;
        i = (i + 1) & (TABLE_SLOTS - 1);
    }
    *size = _table[i].size;
    _table_n--;
    /* Shift later entries back so probe chains stay unbroken. */
    size_t hole = i;
    for (size_t j = (i + 1) & (TABLE_SLOTS - 1); _table[j].ptr;
         j = (j + 1) & (TABLE_SLOTS - 1)) {
        size_t home = _slot(_table[j].ptr);
        if (((j - home) & (TABLE_SLOTS - 1)) >= ((j - hole) & (TABLE_SLOTS - 1))) {
            _table[hole] = _table[j];
            hole = j;
        }
    }
    _table[hole].ptr = NULL;
    return 1;
}

/* ═══════════════════════════════════════════════════════════
 * SECTION 3 — PUBLIC TRACKER: track_alloc / track_free
 *
 * From project spec — exact signatures:
 *   void* track_alloc(void* ptr, size_t size)
 *   void  track_free (void* ptr)
 *
 * The shadow heap below calls these to keep the summary in step.
 * ═══════════════════════════════════════════════════════════ */
void* track_alloc(void* ptr, size_t size) {
    if (!ptr) return NULL;

    pthread_mutex_lock(&_table_lock);
    _stats.total_alloc += size;
    _stats.current     += size;
    _stats.alloc_count++;
    if (_stats.current > _stats.peak) _stats.peak = _stats.current;
    _table_insert(ptr, size);
    pthread_mutex_unlock(&_table_lock);

    return ptr;
}

void track_free(void* ptr) {
    if (!ptr) return;

    pthread_mutex_lock(&_table_lock);
    size_t sz = 0;
    if (_lookup_size(ptr, &sz)) {    /* ignore pointers we never saw */
        _stats.total_free += sz;
        _stats.current    -= (sz < _stats.current) ? sz : _stats.current;
        _stats.free_count++;
    }
    pthread_mutex_unlock(&_table_lock);
}

/* ═══════════════════════════════════════════════════════════
 * SECTION 4 — FULL SHADOW HEAP
 *
 * Called by interpose.c. Block layout:
 *
 *   [ padding/head canary ][ user data ][ tail canary ][ red zone ]
 *
 * Freed blocks are filled with ENGINE_POISON_BYTE and held in a
 * FIFO quarantine. A changed poison byte means something wrote
 * through a dangling pointer (use-after-free / stale realloc).
 * ═══════════════════════════════════════════════════════════ */
static AllocRecord  _pool[ENGINE_MAX_ALLOCS];
static int          _pool_used   = 0;
static AllocRecord* _spare       = NULL;   /* recycled records          */
static AllocRecord* _hash[ENGINE_HASH_BUCKETS];
static AllocRecord* _quarantine[ENGINE_QUARANTINE_BLOCKS];
static int          _q_next      = 0;
static EngineStats  _engine_stats;
static FILE*        _json_file   = NULL;
static int          _initialized = 0;
static int          _finished    = 0;
static uint32_t     _alloc_seq   = 0;
static int          _exiting     = 0;
static int          _guard       = -1;
static int          _event_count = 0;
static pthread_mutex_t _engine_lock = PTHREAD_MUTEX_INITIALIZER;

static inline uint32_t _hash_ptr(void* p) {
    uintptr_t v = (uintptr_t)p;
    v ^= (v >> 16); v *= 0x45d9f3b; v ^= (v >> 16);
    return (uint32_t)(v & (ENGINE_HASH_BUCKETS - 1));
}

static void _shadow_insert(AllocRecord* rec) {
    uint32_t b     = _hash_ptr(rec->user_ptr);
    rec->hash_next = _hash[b];
    _hash[b]       = rec;
}

static void _shadow_remove(AllocRecord* rec) {
    uint32_t b      = _hash_ptr(rec->user_ptr);
    AllocRecord** c = &_hash[b];
    while (*c) {
        if (*c == rec) { *c = rec->hash_next; return; }
        c = &(*c)->hash_next;
    }
}

AllocRecord* engine_find(void* user_ptr) {
    if (!user_ptr) return NULL;
    AllocRecord* c = _hash[_hash_ptr(user_ptr)];
    while (c) { if (c->user_ptr == user_ptr) return c; c = c->hash_next; }
    return NULL;
}

/* The tracked block that contains ptr, if any (for interior pointers). */
static AllocRecord* _find_containing(void* ptr) {
    for (int i = 0; i < _pool_used; i++) {
        AllocRecord* r = &_pool[i];
        if (r->raw_ptr && (uint8_t*)ptr >= (uint8_t*)r->raw_ptr &&
            (uint8_t*)ptr < (uint8_t*)r->raw_ptr + r->raw_size)
            return r;
    }
    return NULL;
}

static AllocRecord* _alloc_record(void) {
    AllocRecord* r;
    if (_spare) { r = _spare; _spare = r->hash_next; }
    else if (_pool_used < ENGINE_MAX_ALLOCS) r = &_pool[_pool_used++];
    else return NULL;
    memset(r, 0, sizeof(*r));
    return r;
}

/* ── Canary helpers ─────────────────────────────────────────── */
void engine_write_canaries(AllocRecord* rec) {
    const uint64_t v = ENGINE_CANARY_VALUE;
    uint8_t* head = (uint8_t*)rec->user_ptr - ENGINE_CANARY_SIZE;
    uint8_t* tail = (uint8_t*)rec->user_ptr + rec->user_size;
    for (int i = 0; i < ENGINE_CANARY_SIZE; i += 8) {
        memcpy(head + i, &v, 8);
        memcpy(tail + i, &v, 8);    /* tail may be unaligned */
    }
}

static int _guard_intact(const uint8_t* p) {
    const uint64_t v = ENGINE_CANARY_VALUE;
    for (int i = 0; i < ENGINE_CANARY_SIZE; i += 8)
        if (memcmp(p + i, &v, 8) != 0) return 0;
    return 1;
}

/* Sets bug flags for newly corrupted guards. 1 = clean. */
int engine_check_canaries(AllocRecord* rec) {
    if (!rec->raw_ptr) return 1;
    int ok = 1;
    if (!_guard_intact((uint8_t*)rec->user_ptr - ENGINE_CANARY_SIZE)) {
        rec->bug_flags |= BUG_UNDERFLOW; ok = 0;
    }
    if (!_guard_intact((uint8_t*)rec->user_ptr + rec->user_size)) {
        rec->bug_flags |= BUG_OVERFLOW; ok = 0;
    }
    return ok;
}

/* ── JSON emitter ───────────────────────────────────────────── */
static void _emit_event(const char* type, AllocRecord* rec, const char* extra) {
    if (!_json_file) return;
    if (_event_count++ > 0) fprintf(_json_file, ",\n");

    fprintf(_json_file, "    {\"type\":\"%s\",\"seq\":%llu,\"ts\":%llu",
            type, (unsigned long long)++_engine_stats.event_seq,
            (unsigned long long)_now_us());

    if (rec) {
        fprintf(_json_file,
            ",\"addr\":\"%p\",\"size\":%zu,\"seq_id\":%u,\"site\":\"%s\",\"bugs\":%d",
            rec->user_ptr, rec->user_size, rec->alloc_seq,
            rec->call_site, rec->bug_flags);
        if (rec->stack_depth > 0) {
            int n = rec->stack_depth < 4 ? rec->stack_depth : 4;
            fprintf(_json_file, ",\"stack\":[");
            for (int i = 0; i < n; i++)
                fprintf(_json_file, "%s\"%p\"", i ? "," : "", rec->stack[i]);
            fprintf(_json_file, "]");
        }
    }
    if (extra) fprintf(_json_file, ",%s", extra);
    fprintf(_json_file, ",\"live_bytes\":%llu,\"live_count\":%llu}",
            (unsigned long long)_engine_stats.current_live_bytes,
            (unsigned long long)_engine_stats.current_live_count);
    if (_event_count % ENGINE_FLUSH_INTERVAL == 0) fflush(_json_file);
}

static void _emit_bug(const char* bug, AllocRecord* rec, const char* detail) {
    char x[256];
    snprintf(x, sizeof(x), "\"bug\":\"%s\",\"detail\":\"%s\"", bug, detail);
    _engine_stats.bugs_detected++;
    _emit_event("BUG", rec, x);
    if (!_quiet && strcmp(bug, "LEAK") != 0)
        fprintf(stderr, "[MemEngine] %s @ %p (%s): %s\n",
                bug, rec->user_ptr, rec->call_site, detail);
}

/* Report guard damage once per direction. */
static void _check_guards(AllocRecord* rec, const char* when) {
    int before = rec->bug_flags;
    if (engine_check_canaries(rec)) return;
    int fresh = rec->bug_flags & ~before;
    char d[160];
    if (fresh & BUG_OVERFLOW) {
        snprintf(d, sizeof(d), "write past the end of a %zu-byte block, found %s",
                 rec->user_size, when);
        _engine_stats.canary_violations++;
        _emit_bug("OVERFLOW", rec, d);
    }
    if (fresh & BUG_UNDERFLOW) {
        snprintf(d, sizeof(d), "write before the start of a %zu-byte block, found %s",
                 rec->user_size, when);
        _engine_stats.canary_violations++;
        _emit_bug("UNDERFLOW", rec, d);
    }
}

/* ── Guard mode ─────────────────────────────────────────────── */
int engine_guard_mode(void) {
    if (_guard < 0) {
        const char* v = getenv("MEMANALYZER_GUARD");
        _guard = v && *v && strcmp(v, "0") != 0;
    }
    return _guard;
}

void* engine_map(size_t* size) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    size_t len  = (*size + page - 1) / page * page;
    void* p = mmap(NULL, len, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return NULL;
    *size = len;
    return p;
}

void engine_unmap_or_free(void* raw, size_t size, int mapped) {
    if (mapped) munmap(raw, size);
    else        __libc_free(raw);
}

static void _unseal(AllocRecord* rec) {
    if (rec->mapped) mprotect(rec->raw_ptr, rec->raw_size, PROT_READ | PROT_WRITE);
}

static void _check_poison(AllocRecord* rec) {
    if (rec->bug_flags & BUG_USE_AFTER_FREE) return;    /* already reported */
    const uint8_t* p = rec->user_ptr;
    for (size_t i = 0; i < rec->user_size; i++) {
        if (p[i] == ENGINE_POISON_BYTE) continue;
        char d[160];
        snprintf(d, sizeof(d), "%s at offset %zu",
                 (rec->bug_flags & BUG_STALE_REALLOC)
                    ? "write through a pointer left stale by realloc"
                    : "write to a freed block", i);
        rec->bug_flags |= BUG_USE_AFTER_FREE;
        _engine_stats.use_after_frees++;
        _emit_bug("USE_AFTER_FREE", rec, d);
        return;
    }
}

static struct sigaction _previous_segv;

/* A touch of a sealed block. Report it, unseal the block and return,
 * so the program carries on. Not strictly async-signal-safe, but the
 * fault is synchronous and in the program's own code, not the engine. */
static void _on_fault(int sig, siginfo_t* info, void* context) {
    (void)sig;
    uint8_t* at = info->si_addr;
    AllocRecord* hit = NULL;
    if (!engine_busy) {
        engine_busy = 1;
        pthread_mutex_lock(&_engine_lock);
        for (int i = 0; i < _pool_used && !hit; i++) {
            AllocRecord* r = &_pool[i];
            if (r->mapped && r->freed && r->raw_ptr && at >= (uint8_t*)r->raw_ptr &&
                at < (uint8_t*)r->raw_ptr + r->raw_size)
                hit = r;
        }
        if (hit && !(hit->bug_flags & BUG_USE_AFTER_FREE)) {
            const char* access = "access to";
            const char* by = "?";
            unsigned long long pc_offset = 0;
#ifdef __x86_64__
            const ucontext_t* uc = context;
            access = (uc->uc_mcontext.gregs[REG_ERR] & 2) ? "write to" : "read of";
            void* pc = (void*)uc->uc_mcontext.gregs[REG_RIP];
            Dl_info where;
            if (dladdr(pc, &where) && where.dli_sname) {
                by = where.dli_sname;
                pc_offset = (char*)pc - (char*)where.dli_saddr;
            }
#else
            (void)context;
#endif
            char d[160];
            snprintf(d, sizeof(d), "%s a freed block at offset %td, in %.60s+0x%llx",
                     access, at - (uint8_t*)hit->user_ptr, by, pc_offset);
            hit->bug_flags |= BUG_USE_AFTER_FREE;
            _engine_stats.use_after_frees++;
            _emit_bug("USE_AFTER_FREE", hit, d);
        }
        if (hit) _unseal(hit);
        pthread_mutex_unlock(&_engine_lock);
        engine_busy = 0;
    }
    /* Not ours: put the old handler back and let the fault recur. */
    if (!hit) sigaction(SIGSEGV, &_previous_segv, NULL);
}

static void _free_slot(AllocRecord* rec) {
    _shadow_remove(rec);
    engine_unmap_or_free(rec->raw_ptr, rec->raw_size, rec->mapped);
    rec->raw_ptr   = NULL;
    rec->hash_next = _spare;
    _spare         = rec;
}

/* Poison a dead block and queue it; release whatever it pushes out. */
static void _retire(AllocRecord* rec) {
    rec->freed = 1;
    rec->free_ts_us = _now_us();
    _engine_stats.total_bytes_freed  += rec->user_size;
    _engine_stats.current_live_bytes -= rec->user_size;
    _engine_stats.current_live_count--;
    if (_exiting) return;              /* released by the caller */

    memset(rec->user_ptr, ENGINE_POISON_BYTE, rec->user_size);
    if (rec->mapped) mprotect(rec->raw_ptr, rec->raw_size, PROT_NONE);

    AllocRecord* old = _quarantine[_q_next];
    if (old) {
        _unseal(old);
        _check_poison(old);
        _free_slot(old);
    }
    _quarantine[_q_next] = rec;
    _q_next = (_q_next + 1) % ENGINE_QUARANTINE_BLOCKS;
}

/* Is ptr in the heap or an anonymous mapping (where malloc memory lives)? */
static int _looks_like_heap(const void* ptr) {
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return 1;
    char line[512];
    int result = 0;
    while (fgets(line, sizeof(line), f)) {
        unsigned long lo, hi;
        char path[256] = "";
        if (sscanf(line, "%lx-%lx %*s %*s %*s %*s %255s", &lo, &hi, path) < 2)
            continue;
        if ((uintptr_t)ptr >= lo && (uintptr_t)ptr < hi) {
            result = path[0] == '\0' || strcmp(path, "[heap]") == 0 ||
                     strncmp(path, "[anon", 5) == 0;
            break;
        }
    }
    fclose(f);
    return result;
}

/* ── fork() ────────────────────────────────────────────────── */
/* Only the parent writes the trace. Without this, parent and child
 * would interleave into one file and corrupt it. */
static void _fork_prepare(void) {
    engine_busy = 1;
    pthread_mutex_lock(&_engine_lock);
    pthread_mutex_lock(&_table_lock);
    if (_json_file) fflush(_json_file);
}

static void _fork_parent(void) {
    pthread_mutex_unlock(&_table_lock);
    pthread_mutex_unlock(&_engine_lock);
    engine_busy = 0;
}

static void _fork_child(void) {
    _json_file = NULL;      /* not closed: the parent still owns it */
    _quiet = 1;
    _finished = 1;
    _fork_parent();
}

/* ── engine_init / engine_shutdown ─────────────────────────── */
static void _init_locked(void) {
    if (_initialized) return;
    _initialized = 1;
    pthread_atfork(_fork_prepare, _fork_parent, _fork_child);
    const char* owner = getenv("MEMANALYZER_PID");
    int foreign = owner && atol(owner) != (long)getpid();
    if (engine_guard_mode()) {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_sigaction = _on_fault;
        sa.sa_flags = SA_SIGINFO;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGSEGV, &sa, &_previous_segv);
        _engine_stats.guard_mode = 1;
    }
    if (foreign) { _quiet = 1; _finished = 1; return; }
    _json_file = fopen(ENGINE_JSON_PATH, "w");
    if (!_json_file) { perror("engine: cannot open " ENGINE_JSON_PATH); return; }
    fprintf(_json_file, "{\n  \"events\": [\n");
    fflush(_json_file);
    fprintf(stderr, "[MemEngine] Initialized → %s\n", ENGINE_JSON_PATH);
}

void engine_init(void) {
    int was_busy = engine_busy;
    engine_busy = 1;
    pthread_mutex_lock(&_engine_lock);
    _init_locked();
    pthread_mutex_unlock(&_engine_lock);
    engine_busy = was_busy;
}

void engine_shutdown(void) {
    int was_busy = engine_busy;
    engine_busy = 1;
    pthread_mutex_lock(&_engine_lock);
    if (!_initialized || _finished) {
        pthread_mutex_unlock(&_engine_lock);
        engine_busy = was_busy;
        return;
    }
    _finished = 1;

    for (int i = 0; i < _pool_used; i++) {
        AllocRecord* rec = &_pool[i];
        if (!rec->raw_ptr) continue;
        if (rec->freed) {
            _unseal(rec);
            _check_guards(rec, "at exit");
            _check_poison(rec);
        } else {
            _check_guards(rec, "at exit");
            rec->bug_flags |= BUG_LEAK;
            _emit_bug("LEAK", rec, "still allocated at program exit");
        }
    }

    if (_json_file) {
        EngineStats* s = &_engine_stats;
        fprintf(_json_file, "\n  ],\n"
            "  \"stats\": {"
            "\"total_allocs\":%llu,\"total_frees\":%llu,\"total_reallocs\":%llu,"
            "\"total_bytes_allocated\":%llu,\"total_bytes_freed\":%llu,"
            "\"peak_live_bytes\":%llu,\"current_live_bytes\":%llu,"
            "\"current_live_count\":%llu,\"bugs_detected\":%llu,"
            "\"canary_violations\":%llu,\"double_frees\":%llu,"
            "\"use_after_frees\":%llu,\"untracked_allocs\":%llu,\"guard_mode\":%llu,\"block_overhead\":%d}\n}\n",
            (unsigned long long)s->total_allocs,
            (unsigned long long)s->total_frees,
            (unsigned long long)s->total_reallocs,
            (unsigned long long)s->total_bytes_allocated,
            (unsigned long long)s->total_bytes_freed,
            (unsigned long long)s->peak_live_bytes,
            (unsigned long long)s->current_live_bytes,
            (unsigned long long)s->current_live_count,
            (unsigned long long)s->bugs_detected,
            (unsigned long long)s->canary_violations,
            (unsigned long long)s->double_frees,
            (unsigned long long)s->use_after_frees,
            (unsigned long long)s->untracked_allocs,
            (unsigned long long)s->guard_mode,
            (int)(ENGINE_RAW_SIZE(0)));
        fclose(_json_file);
        _json_file = NULL;
    }
    if (_engine_stats.untracked_allocs)
        fprintf(stderr, "[MemEngine] %llu allocations were not checked; "
                "rebuild with a larger -DENGINE_MAX_ALLOCS\n",
                (unsigned long long)_engine_stats.untracked_allocs);
    /* Keep tracking: later destructors may still free our blocks. */
    pthread_mutex_unlock(&_engine_lock);
    engine_busy = was_busy;
}

static int _single_threaded(void) {
    DIR* d = opendir("/proc/self/task");
    if (!d) return 0;
    int n = 0;
    for (struct dirent* e; (e = readdir(d)); )
        if (e->d_name[0] != '.') n++;
    closedir(d);
    return n == 1;
}

/* glibc keeps buffers (stdout's, for one) for the life of the process.
 * Ask it to free them, as Valgrind does, so they aren't called leaks.
 * Unsafe while other threads may still be using libc. */
static void _release_libc_memory(void) {
    engine_busy = 1;
    void (*freeres)(void) = NULL;
    void (*cxx_freeres)(void) = NULL;
    *(void**)&freeres     = dlsym(RTLD_DEFAULT, "__libc_freeres");
    *(void**)&cxx_freeres = dlsym(RTLD_DEFAULT, "_ZN9__gnu_cxx9__freeresEv");
    int alone = _single_threaded();
    fflush(NULL);
    engine_busy = 0;                    /* these frees are tracked ones */
    if (!alone) return;
    _exiting = 1;
    if (cxx_freeres) cxx_freeres();
    if (freeres) freeres();
}

/* A static wrapper: GCC drops the priority if the attribute is put on
 * a function the header already declared. */
__attribute__((destructor(101)))
static void _shutdown_at_exit(void) {
    if (!_initialized || _finished) return;
    _release_libc_memory();
    engine_shutdown();
}

/* ── on_alloc / on_free / on_realloc (called by interpose.c) ── */

/* Returns NULL when the record pool is exhausted. */
static AllocRecord* _register(void* raw, size_t pad, size_t size,
                              size_t raw_size, int mapped, const char* site) {
    AllocRecord* rec = _alloc_record();
    if (!rec) { _engine_stats.untracked_allocs++; return NULL; }
    rec->raw_ptr     = raw;
    rec->user_ptr    = (uint8_t*)raw + pad;
    rec->user_size   = size;
    rec->raw_size    = raw_size;
    rec->mapped      = mapped;
    rec->alloc_ts_us = _now_us();
    rec->alloc_seq   = ++_alloc_seq;
    snprintf(rec->call_site, sizeof(rec->call_site), "%s", site);
    rec->stack_depth = backtrace(rec->stack, ENGINE_MAX_STACK_DEPTH);
    engine_write_canaries(rec);
    _shadow_insert(rec);

    _engine_stats.total_bytes_allocated += size;
    _engine_stats.current_live_bytes    += size;
    _engine_stats.current_live_count++;
    if (_engine_stats.current_live_bytes > _engine_stats.peak_live_bytes)
        _engine_stats.peak_live_bytes = _engine_stats.current_live_bytes;
    return rec;
}

void* engine_on_alloc(void* raw, size_t pad, size_t size,
                      size_t raw_size, int mapped, const char* site) {
    pthread_mutex_lock(&_engine_lock);
    _init_locked();

    void* user = NULL;
    AllocRecord* rec = _register(raw, pad, size, raw_size, mapped, site);
    if (rec) {
        _engine_stats.total_allocs++;
        _emit_event("ALLOC", rec, NULL);
        user = rec->user_ptr;
        track_alloc(user, size);
    }
    pthread_mutex_unlock(&_engine_lock);
    return user;
}

void engine_on_free(void* user_ptr, const char* site) {
    if (!user_ptr) return;
    pthread_mutex_lock(&_engine_lock);
    _init_locked();

    char d[160];
    AllocRecord* rec = engine_find(user_ptr);
    if (rec && rec->freed) {
        rec->bug_flags |= BUG_DOUBLE_FREE;
        _engine_stats.double_frees++;
        snprintf(d, sizeof(d), "second free() from %s", site);
        _emit_bug("DOUBLE_FREE", rec, d);
    } else if (rec) {
        _check_guards(rec, "at free()");
        _engine_stats.total_frees++;
        track_free(user_ptr);
        _retire(rec);
        _emit_event("FREE", rec, NULL);
        if (_exiting) _free_slot(rec);
    } else {
        AllocRecord* owner = _find_containing(user_ptr);
        if (!owner && _looks_like_heap(user_ptr)) {
            __libc_free(user_ptr);      /* allocated while we weren't looking */
        } else {
            if (owner)
                snprintf(d, sizeof(d), "interior pointer, offset %td into a block from %s",
                         (uint8_t*)user_ptr - (uint8_t*)owner->user_ptr,
                         owner->call_site);
            else
                snprintf(d, sizeof(d), "pointer is not heap memory");
            AllocRecord fake = {0};
            fake.user_ptr = user_ptr; fake.bug_flags = BUG_INVALID_FREE;
            snprintf(fake.call_site, sizeof(fake.call_site), "%s", site);
            _emit_bug("INVALID_FREE", &fake, d);
        }
    }
    pthread_mutex_unlock(&_engine_lock);
}

BlockState engine_block_state(void* user_ptr, size_t* size) {
    pthread_mutex_lock(&_engine_lock);
    AllocRecord* rec = engine_find(user_ptr);
    BlockState state = !rec ? ENGINE_UNTRACKED : rec->freed ? ENGINE_FREED : ENGINE_LIVE;
    if (state == ENGINE_LIVE) *size = rec->user_size;
    pthread_mutex_unlock(&_engine_lock);
    return state;
}

void engine_on_stale_realloc(void* user_ptr, const char* site) {
    pthread_mutex_lock(&_engine_lock);
    AllocRecord* rec = engine_find(user_ptr);
    if (rec) {
        char d[160];
        snprintf(d, sizeof(d), "freed block passed to %s", site);
        rec->bug_flags |= BUG_USE_AFTER_FREE;
        _engine_stats.use_after_frees++;
        _emit_bug("USE_AFTER_FREE", rec, d);
    }
    pthread_mutex_unlock(&_engine_lock);
}

/* The block always moves, so stale pointers hit quarantined memory. */
void* engine_on_realloc(void* old_user, void* new_raw, size_t pad,
                        size_t new_size, size_t raw_size, int mapped,
                        const char* site) {
    pthread_mutex_lock(&_engine_lock);
    AllocRecord* old = engine_find(old_user);
    AllocRecord* rec = old && !old->freed
        ? _register(new_raw, pad, new_size, raw_size, mapped, site) : NULL;
    if (!rec) {
        pthread_mutex_unlock(&_engine_lock);
        return NULL;
    }
    _check_guards(old, "at realloc()");

    size_t old_size = old->user_size;
    void* user = rec->user_ptr;
    memcpy(user, old_user, old_size < new_size ? old_size : new_size);

    old->bug_flags |= BUG_STALE_REALLOC;
    track_free(old_user);
    _retire(old);
    if (_exiting) _free_slot(old);
    _engine_stats.total_reallocs++;
    char x[128];
    snprintf(x, sizeof(x), "\"old_ptr\":\"%p\",\"old_size\":%zu,\"new_size\":%zu",
             old_user, old_size, new_size);
    _emit_event("REALLOC", rec, x);
    track_alloc(user, new_size);
    pthread_mutex_unlock(&_engine_lock);
    return user;
}

EngineStats* engine_get_stats(void) { return &_engine_stats; }

void engine_flush_json(void) { if (_json_file) fflush(_json_file); }

static uint64_t _now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)(ts.tv_sec * 1000000ULL + ts.tv_nsec / 1000ULL);
}
