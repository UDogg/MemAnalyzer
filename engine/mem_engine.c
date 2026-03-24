/* ============================================================
 * mem_engine.c  —  MemAnalyzer Introspection Engine v2
 *
 * Three sub-systems:
 *   1. Lightweight stats  — _stats struct, track_alloc/track_free,
 *                           _report() destructor
 *   2. Size-tracking table — _table[MAX_TRACKED] + _lookup_size()
 *   3. Full shadow heap   — canary guards, hash table, JSON reporter
 *                           (used by --wrap path in interceptor.c)
 *
 * Both the --wrap interceptor (interceptor.c) and the LD_PRELOAD
 * shim (preload.c) funnel into track_alloc / track_free. The
 * --wrap path additionally activates the shadow heap for canary
 * detection and JSON streaming.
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

static void      _shadow_insert(AllocRecord* rec);
static void      _shadow_remove(AllocRecord* rec);
static uint64_t  _now_us(void);
static void      _emit_event(const char* type, AllocRecord* rec, const char* extra);
static size_t    _lookup_size(void* ptr);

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

__attribute__((destructor))
static void _report(void) {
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
 * free() via LD_PRELOAD doesn't receive a size argument.
 * We store every live ptr→size pair here so track_free()
 * can recover it and keep _stats.current accurate.
 * ═══════════════════════════════════════════════════════════ */
#define MAX_TRACKED 65536

static struct { void* ptr; size_t size; } _table[MAX_TRACKED];
static int _table_n = 0;
static pthread_mutex_t _table_lock = PTHREAD_MUTEX_INITIALIZER;

/* Scan for ptr, zero the slot, and return its size (0 = not found). */
static size_t _lookup_size(void* ptr) {
    for (int i = 0; i < _table_n; i++) {
        if (_table[i].ptr == ptr) {
            size_t sz     = _table[i].size;
            _table[i].ptr = NULL;   /* invalidate */
            return sz;
        }
    }
    return 0;
}

static void _table_insert(void* ptr, size_t size) {
    /* Prefer reusing an invalidated slot over appending */
    for (int i = 0; i < _table_n; i++) {
        if (_table[i].ptr == NULL) {
            _table[i].ptr  = ptr;
            _table[i].size = size;
            return;
        }
    }
    if (_table_n < MAX_TRACKED) {
        _table[_table_n].ptr  = ptr;
        _table[_table_n].size = size;
        _table_n++;
    }
}

/* ═══════════════════════════════════════════════════════════
 * SECTION 3 — PUBLIC TRACKER: track_alloc / track_free
 *
 * From project spec — exact signatures:
 *   void* track_alloc(void* ptr, size_t size)
 *   void  track_free (void* ptr)
 *
 * Called by both interceptor.c (--wrap) and preload.c (LD_PRELOAD).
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
    size_t sz = _lookup_size(ptr);   /* get remembered size */
    _stats.total_free += sz;
    _stats.current    -= (sz < _stats.current) ? sz : _stats.current;
    _stats.free_count++;
    pthread_mutex_unlock(&_table_lock);
}

/* ═══════════════════════════════════════════════════════════
 * SECTION 4 — FULL SHADOW HEAP (--wrap path only)
 *
 * engine_on_alloc / engine_on_free are called by interceptor.c.
 * They layer canary detection and JSON reporting on top of the
 * track_alloc / track_free primitives above.
 * ═══════════════════════════════════════════════════════════ */
static AllocRecord  _pool[ENGINE_MAX_ALLOCS];
static int          _pool_used   = 0;
static AllocRecord* _hash[ENGINE_HASH_BUCKETS];
static EngineStats  _engine_stats;
static FILE*        _json_file   = NULL;
static int          _initialized = 0;
static int          _in_engine   = 0;
static uint32_t     _alloc_seq   = 0;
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
    uint32_t b     = _hash_ptr(user_ptr);
    AllocRecord* c = _hash[b];
    while (c) { if (c->user_ptr == user_ptr) return c; c = c->hash_next; }
    return NULL;
}

static AllocRecord* _alloc_record(void) {
    if (_pool_used >= ENGINE_MAX_ALLOCS) return NULL;
    AllocRecord* r = &_pool[_pool_used++];
    memset(r, 0, sizeof(*r));
    return r;
}

/* ── Canary helpers ─────────────────────────────────────────── */
void engine_write_canaries(AllocRecord* rec) {
    uint8_t* raw  = (uint8_t*)rec->raw_ptr;
    uint8_t* tail = raw + ENGINE_CANARY_SIZE + rec->user_size;
    for (int i = 0; i < ENGINE_CANARY_SIZE; i += 8) {
        *((uint64_t*)(raw  + i)) = ENGINE_CANARY_VALUE;
        *((uint64_t*)(tail + i)) = ENGINE_CANARY_VALUE;
    }
}

int engine_check_canaries(AllocRecord* rec) {
    if (!rec->raw_ptr) return 1;
    uint8_t* raw  = (uint8_t*)rec->raw_ptr;
    uint8_t* tail = raw + ENGINE_CANARY_SIZE + rec->user_size;
    int ok = 1;
    for (int i = 0; i < ENGINE_CANARY_SIZE; i += 8) {
        if (*((uint64_t*)(raw + i)) != ENGINE_CANARY_VALUE) {
            rec->bug_flags |= BUG_UNDERFLOW;
            _engine_stats.canary_violations++; _engine_stats.bugs_detected++;
            ok = 0; break;
        }
    }
    for (int i = 0; i < ENGINE_CANARY_SIZE; i += 8) {
        if (*((uint64_t*)(tail + i)) != ENGINE_CANARY_VALUE) {
            rec->bug_flags |= BUG_OVERFLOW;
            _engine_stats.canary_violations++; _engine_stats.bugs_detected++;
            ok = 0; break;
        }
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

/* ── engine_init / engine_shutdown ─────────────────────────── */
void engine_init(void) {
    if (_initialized) return;
    memset(_pool, 0, sizeof(_pool));
    memset(_hash, 0, sizeof(_hash));
    memset(&_engine_stats, 0, sizeof(_engine_stats));
    _json_file = fopen(ENGINE_JSON_PATH, "w");
    if (!_json_file) { perror("engine: cannot open " ENGINE_JSON_PATH); return; }
    fprintf(_json_file, "{\n  \"events\": [\n");
    fflush(_json_file);
    _initialized = 1;
    fprintf(stderr, "[MemEngine] Initialized → %s\n", ENGINE_JSON_PATH);
}

__attribute__((destructor))
void engine_shutdown(void) {
    if (!_initialized || _in_engine) return;
    _in_engine = 1;

    for (int i = 0; i < _pool_used; i++) {
        AllocRecord* rec = &_pool[i];
        if (!rec->freed && rec->raw_ptr) {
            if (!engine_check_canaries(rec)) {
                const char* bt = (rec->bug_flags & BUG_OVERFLOW) ? "OVERFLOW" : "UNDERFLOW";
                char x[64]; snprintf(x, sizeof(x), "\"bug\":\"%s\"", bt);
                _emit_event("BUG", rec, x);
                fprintf(stderr, "[MemEngine] CANARY %s @ %p (%s)\n",
                        bt, rec->user_ptr, rec->call_site);
            }
            rec->bug_flags |= BUG_LEAK;
            _engine_stats.bugs_detected++;
            _emit_event("BUG", rec, "\"bug\":\"LEAK\"");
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
            "\"use_after_frees\":%llu}\n}\n",
            s->total_allocs, s->total_frees, s->total_reallocs,
            s->total_bytes_allocated, s->total_bytes_freed,
            s->peak_live_bytes, s->current_live_bytes, s->current_live_count,
            s->bugs_detected, s->canary_violations,
            s->double_frees, s->use_after_frees);
        fclose(_json_file);
    }
    _in_engine = 0;
}

/* ── on_alloc / on_free / on_realloc (called by interceptor.c) ─ */
void* engine_on_alloc(void* raw_ptr, size_t size, const char* site) {
    if (!raw_ptr || !_initialized || _in_engine)
        return track_alloc(raw_ptr, size);

    _in_engine = 1;
    pthread_mutex_lock(&_engine_lock);

    AllocRecord* rec = _alloc_record();
    if (!rec) {
        pthread_mutex_unlock(&_engine_lock);
        _in_engine = 0;
        return track_alloc(raw_ptr, size);
    }

    rec->raw_ptr     = raw_ptr;
    rec->user_ptr    = (uint8_t*)raw_ptr + ENGINE_CANARY_SIZE;
    rec->user_size   = size;
    rec->raw_size    = size + 2 * ENGINE_CANARY_SIZE;
    rec->alloc_ts_us = _now_us();
    rec->alloc_seq   = ++_alloc_seq;
    strncpy(rec->call_site, site, sizeof(rec->call_site) - 1);
    rec->stack_depth = backtrace(rec->stack, ENGINE_MAX_STACK_DEPTH);
    engine_write_canaries(rec);
    _shadow_insert(rec);

    _engine_stats.total_allocs++;
    _engine_stats.total_bytes_allocated += size;
    _engine_stats.current_live_bytes    += size;
    _engine_stats.current_live_count++;
    if (_engine_stats.current_live_bytes > _engine_stats.peak_live_bytes)
        _engine_stats.peak_live_bytes = _engine_stats.current_live_bytes;

    _emit_event("ALLOC", rec, NULL);
    track_alloc(rec->user_ptr, size);   /* keep _stats in sync */

    pthread_mutex_unlock(&_engine_lock);
    _in_engine = 0;
    return rec->user_ptr;
}

void engine_on_free(void* user_ptr, const char* site) {
    if (!user_ptr || !_initialized || _in_engine) {
        track_free(user_ptr); return;
    }
    _in_engine = 1;
    pthread_mutex_lock(&_engine_lock);

    AllocRecord* rec = engine_find(user_ptr);
    if (!rec) {
        char x[128];
        snprintf(x, sizeof(x), "\"bug\":\"INVALID_FREE\",\"site\":\"%s\"", site);
        AllocRecord fake = {0};
        fake.user_ptr = user_ptr; fake.bug_flags = BUG_INVALID_FREE;
        strncpy(fake.call_site, site, 63);
        _engine_stats.bugs_detected++;
        _emit_event("BUG", &fake, x);
        pthread_mutex_unlock(&_engine_lock); _in_engine = 0; return;
    }
    if (rec->freed) {
        rec->bug_flags |= BUG_DOUBLE_FREE;
        _engine_stats.double_frees++; _engine_stats.bugs_detected++;
        _emit_event("BUG", rec, "\"bug\":\"DOUBLE_FREE\"");
        pthread_mutex_unlock(&_engine_lock); _in_engine = 0; return;
    }
    if (!engine_check_canaries(rec)) {
        const char* bt = (rec->bug_flags & BUG_OVERFLOW) ? "OVERFLOW" : "UNDERFLOW";
        char x[64]; snprintf(x, sizeof(x), "\"bug\":\"%s\"", bt);
        _emit_event("BUG", rec, x);
    }

    rec->freed = 1; rec->free_ts_us = _now_us();
    _engine_stats.total_frees++;
    _engine_stats.total_bytes_freed  += rec->user_size;
    _engine_stats.current_live_bytes -= rec->user_size;
    _engine_stats.current_live_count--;
    _shadow_remove(rec);
    _emit_event("FREE", rec, NULL);
    track_free(user_ptr);

    pthread_mutex_unlock(&_engine_lock);
    _in_engine = 0;
}

void* engine_on_realloc(void* old_user, void* new_raw,
                         size_t old_sz, size_t new_sz, const char* site) {
    if (!_initialized || _in_engine) return track_alloc(new_raw, new_sz);
    _in_engine = 1;
    pthread_mutex_lock(&_engine_lock);

    if (old_user) {
        AllocRecord* o = engine_find(old_user);
        if (o && !o->freed) {
            o->freed = 1; o->free_ts_us = _now_us();
            _shadow_remove(o);
            _engine_stats.current_live_bytes -= o->user_size;
            _engine_stats.current_live_count--;
            _engine_stats.total_frees++;
        }
        track_free(old_user);
    }

    void* user_ptr = new_raw;
    if (new_raw && new_sz > 0) {
        AllocRecord* rec = _alloc_record();
        if (rec) {
            rec->raw_ptr     = new_raw;
            rec->user_ptr    = (uint8_t*)new_raw + ENGINE_CANARY_SIZE;
            rec->user_size   = new_sz;
            rec->raw_size    = new_sz + 2 * ENGINE_CANARY_SIZE;
            rec->alloc_ts_us = _now_us();
            rec->alloc_seq   = ++_alloc_seq;
            snprintf(rec->call_site, sizeof(rec->call_site), "realloc@%s", site);
            rec->stack_depth = backtrace(rec->stack, ENGINE_MAX_STACK_DEPTH);
            engine_write_canaries(rec);
            _shadow_insert(rec);
            _engine_stats.total_reallocs++;
            _engine_stats.total_bytes_allocated += new_sz;
            _engine_stats.current_live_bytes    += new_sz;
            _engine_stats.current_live_count++;
            if (_engine_stats.current_live_bytes > _engine_stats.peak_live_bytes)
                _engine_stats.peak_live_bytes = _engine_stats.current_live_bytes;
            char x[128];
            snprintf(x, sizeof(x), "\"old_ptr\":\"%p\",\"old_size\":%zu,\"new_size\":%zu",
                     old_user, old_sz, new_sz);
            _emit_event("REALLOC", rec, x);
            track_alloc(rec->user_ptr, new_sz);
            user_ptr = rec->user_ptr;
        }
    }
    pthread_mutex_unlock(&_engine_lock);
    _in_engine = 0;
    return user_ptr;
}

EngineStats* engine_get_stats(void) { return &_engine_stats; }

void engine_flush_json(void) { if (_json_file) fflush(_json_file); }

static uint64_t _now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)(ts.tv_sec * 1000000ULL + ts.tv_nsec / 1000ULL);
}
