/* ============================================================
 * interpose.c  —  MemAnalyzer allocator interposition
 *
 * Defines malloc, free and friends. Being defined in the program
 * (or in a preloaded library) they take precedence over glibc's
 * for every caller: the program, its shared libraries and libc
 * itself. glibc's allocator stays reachable as __libc_*.
 *
 *   raw  = __libc_malloc(pad + size + tail canary + red zone)
 *   user = raw + pad          (pad = 16, or the alignment asked)
 *
 * One object serves both modes:
 *   linked     gcc app.c build/memanalyzer.o -rdynamic -lpthread -ldl
 *   preloaded  LD_PRELOAD=build/libmemanalyzer.so ./app
 *
 * engine_busy marks "inside the engine": its own allocations go
 * straight to glibc.
 * ============================================================ */

#define _GNU_SOURCE
#include "mem_engine.h"
#include <dlfcn.h>
#include <errno.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern void* __libc_malloc  (size_t);
extern void* __libc_calloc  (size_t, size_t);
extern void* __libc_realloc (void*, size_t);
extern void* __libc_memalign(size_t, size_t);
extern void  __libc_free    (void*);

#define CALLER __builtin_return_address(0)

/* "malloc@function+0x1f", or "malloc@binary+0x11a9" without symbols.
 * Returns 0 for the dynamic loader's own bookkeeping, which it never
 * frees and which would otherwise be reported as leaks. */
static int _site(char* out, size_t n, const char* op, void* caller) {
    Dl_info info;
    if (!dladdr(caller, &info) || !info.dli_fname) {
        snprintf(out, n, "%s@%p", op, caller);
        return 1;
    }
    const char* file = strrchr(info.dli_fname, '/');
    file = file ? file + 1 : info.dli_fname;
    if (!strncmp(file, "ld-", 3)) return 0;

    if (info.dli_sname)
        snprintf(out, n, "%s@%.40s+0x%tx", op, info.dli_sname,
                 (char*)caller - (char*)info.dli_saddr);
    else
        snprintf(out, n, "%s@%.40s+0x%tx", op, file,
                 (char*)caller - (char*)info.dli_fbase);
    return 1;
}

static void* _plain(size_t size, size_t align) {
    return align > 16 ? __libc_memalign(align, size) : __libc_malloc(size);
}

/* A block with room for guards. Page-backed in guard mode. */
typedef struct { void* raw; size_t pad, raw_size; int mapped; } Block;

static int _new_block(Block* b, size_t size, size_t align) {
    b->pad = align > 16 ? align : 16;
    if (b->pad > SIZE_MAX / 4 || size > SIZE_MAX / 2) return 0;
    b->raw_size = b->pad + size + ENGINE_CANARY_SIZE + ENGINE_REDZONE_SIZE;
    b->mapped = 0;
    if (engine_guard_mode() && b->pad <= (size_t)sysconf(_SC_PAGESIZE)) {
        b->raw = engine_map(&b->raw_size);
        if (b->raw) { b->mapped = 1; return 1; }
        b->raw_size = b->pad + size + ENGINE_CANARY_SIZE + ENGINE_REDZONE_SIZE;
    }
    b->raw = _plain(b->raw_size, b->pad);
    return b->raw != NULL;
}

static void* _allocate(size_t size, size_t align, int zero,
                       const char* op, void* caller) {
    if (engine_busy) {
        void* p = _plain(size, align);
        if (p && zero) memset(p, 0, size);
        return p;
    }
    engine_busy = 1;
    char site[64];
    void* user = NULL;
    Block b;
    int tracked = _site(site, sizeof(site), op, caller);

    if (tracked) {
        if (_new_block(&b, size, align)) {
            if (zero && !b.mapped) memset(b.raw, 0, b.raw_size);
            user = engine_on_alloc(b.raw, b.pad, size, b.raw_size, b.mapped, site);
            if (!user) {                        /* record pool is full */
                engine_unmap_or_free(b.raw, b.raw_size, b.mapped);
                tracked = 0;
            }
        } else {
            errno = ENOMEM;
        }
    }
    if (!tracked) {
        user = _plain(size, align);
        if (user && zero) memset(user, 0, size);
    }
    engine_busy = 0;
    return user;
}

static void _release(void* ptr, void* caller) {
    if (!ptr) return;
    if (engine_busy) { __libc_free(ptr); return; }
    engine_busy = 1;
    char site[64];
    if (!_site(site, sizeof(site), "free", caller))
        snprintf(site, sizeof(site), "free@loader");
    engine_on_free(ptr, site);
    engine_busy = 0;
}

static void* _resize(void* old, size_t size, void* caller) {
    if (engine_busy) return __libc_realloc(old, size);
    if (!old) return _allocate(size, 0, 0, "realloc", caller);
    if (size == 0) { _release(old, caller); return NULL; }

    engine_busy = 1;
    char site[64];
    if (!_site(site, sizeof(site), "realloc", caller))
        snprintf(site, sizeof(site), "realloc@loader");

    size_t old_size = 0;
    void* user = NULL;
    Block b;
    int state = engine_block_state(old, &old_size);
    if (state == ENGINE_UNTRACKED) {
        user = __libc_realloc(old, size);
    } else if (state == ENGINE_FREED) {
        engine_on_stale_realloc(old, site);
        errno = ENOMEM;
    } else if (_new_block(&b, size, 0)) {
        user = engine_on_realloc(old, b.raw, b.pad, size, b.raw_size, b.mapped, site);
        if (!user) {                            /* record pool is full */
            engine_unmap_or_free(b.raw, b.raw_size, b.mapped);
            user = __libc_malloc(size);
            if (user) {
                memcpy(user, old, old_size < size ? old_size : size);
                engine_on_free(old, site);
            }
        }
    } else {
        errno = ENOMEM;                         /* old block still valid */
    }
    engine_busy = 0;
    return user;
}

/* ── The replaced allocator ─────────────────────────────────── */
void* malloc(size_t size)  { return _allocate(size, 0, 0, "malloc", CALLER); }
void  free(void* ptr)      { _release(ptr, CALLER); }
void* realloc(void* p, size_t size) { return _resize(p, size, CALLER); }

void* calloc(size_t n, size_t size) {
    if (size && n > SIZE_MAX / size) { errno = ENOMEM; return NULL; }
    return _allocate(n * size, 0, 1, "calloc", CALLER);
}

void* reallocarray(void* p, size_t n, size_t size) {
    if (size && n > SIZE_MAX / size) { errno = ENOMEM; return NULL; }
    return _resize(p, n * size, CALLER);
}

void* memalign(size_t align, size_t size) {
    if (!align || (align & (align - 1))) { errno = EINVAL; return NULL; }
    return _allocate(size, align, 0, "memalign", CALLER);
}

void* aligned_alloc(size_t align, size_t size) {
    if (!align || (align & (align - 1))) { errno = EINVAL; return NULL; }
    return _allocate(size, align, 0, "aligned_alloc", CALLER);
}

int posix_memalign(void** out, size_t align, size_t size) {
    if (align % sizeof(void*) || !align || (align & (align - 1))) return EINVAL;
    void* p = _allocate(size, align, 0, "posix_memalign", CALLER);
    if (!p) return ENOMEM;
    *out = p;
    return 0;
}

void* valloc(size_t size) {
    return _allocate(size, (size_t)sysconf(_SC_PAGESIZE), 0, "valloc", CALLER);
}

void* pvalloc(size_t size) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    if (size > SIZE_MAX - page) { errno = ENOMEM; return NULL; }
    return _allocate((size + page - 1) / page * page, page, 0, "pvalloc", CALLER);
}

size_t malloc_usable_size(void* ptr) {
    static size_t (*real)(void*);
    if (!ptr) return 0;
    int was_busy = engine_busy;
    engine_busy = 1;
    size_t size = 0;
    if (was_busy || engine_block_state(ptr, &size) == ENGINE_UNTRACKED) {
        if (!real) *(void**)&real = dlsym(RTLD_NEXT, "malloc_usable_size");
        size = real ? real(ptr) : 0;
    }
    engine_busy = was_busy;
    return size;
}

/* libc's strdup would be attributed to "strdup", not to its caller. */
char* strdup(const char* s) {
    size_t len = strlen(s) + 1;
    char* p = _allocate(len, 0, 0, "strdup", CALLER);
    if (p) memcpy(p, s, len);
    return p;
}

char* strndup(const char* s, size_t n) {
    size_t len = strnlen(s, n);
    char* p = _allocate(len + 1, 0, 0, "strndup", CALLER);
    if (p) { memcpy(p, s, len); p[len] = '\0'; }
    return p;
}

#ifdef MA_PRELOAD
/* Record which process owns the trace. exec keeps the pid, so a
 * wrapper script hands tracing on to the program it execs; child
 * processes have other pids and leave the file alone. */
__attribute__((constructor))
static void _claim_trace(void) {
    int was_busy = engine_busy;
    engine_busy = 1;
    char pid[24];
    snprintf(pid, sizeof(pid), "%ld", (long)getpid());
    setenv("MEMANALYZER_PID", pid, 0);      /* keeps an existing owner */
    engine_busy = was_busy;
}
#endif
