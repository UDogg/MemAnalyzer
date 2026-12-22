/* ============================================================
 * preload.c  —  MemAnalyzer LD_PRELOAD Shim
 *
 * An alternative to the --wrap interceptor. Compile as a
 * shared library and inject into any process at launch with
 * no recompilation of the target:
 *
 *   gcc -shared -fPIC -o build/memanalyzer.so \
 *       engine/preload.c engine/mem_engine.c   \
 *       -Iengine -lpthread -ldl -rdynamic
 *
 *   LD_PRELOAD=./build/memanalyzer.so ./your_program
 *
 * How it works:
 *   __attribute__((constructor)) resolves the NEXT symbol in
 *   the dynamic linker chain — i.e. the real glibc malloc —
 *   via dlsym(RTLD_NEXT, "malloc"). Our overrides intercept
 *   every malloc/free/calloc/realloc call in the process,
 *   call track_alloc / track_free in mem_engine.c, and
 *   forward to the real allocator.
 *
 * Trade-offs vs --wrap:
 *   LD_PRELOAD  — zero recompilation; works on pre-built binaries;
 *                 no canary guards, only 128 bytes of slack;
 *                 lighter weight, just _stats + size table.
 *   --wrap      — requires recompilation; full canary detection;
 *                 JSON event stream; shadow heap.
 * ============================================================ */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>

/* track_alloc / track_free live in mem_engine.c */
extern void* track_alloc(void* ptr, size_t size);
extern void  track_free (void* ptr);

/* ── Real allocator function pointers ──────────────────────── */
static void* (*real_malloc) (size_t)        = NULL;
static void  (*real_free)   (void*)         = NULL;
static void* (*real_realloc)(void*, size_t) = NULL;
static void* (*real_calloc) (size_t, size_t)= NULL;

/* Guard against calls during dlsym() itself — dlsym internally
 * calls malloc; without this guard we'd recurse infinitely.
 * Thread-local so each thread gets its own flag. */
static __thread int _in_init = 0;

/* Tiny emergency allocator used only during _init() before
 * real_malloc is resolved. dlsym may call malloc; we serve
 * those calls from a small static buffer instead. */
#define BOOTSTRAP_BUF_SIZE 4096
static char   _bootstrap_buf[BOOTSTRAP_BUF_SIZE];
static size_t _bootstrap_used = 0;

/* Slack added to each block so a modest overrun doesn't corrupt
 * glibc's metadata and kill the program before the summary. */
#define SLACK 128
static size_t _pad(size_t n) { return n <= SIZE_MAX - SLACK ? n + SLACK : n; }

static void* _bootstrap_malloc(size_t size) {
    /* Align to 16 bytes */
    size = (size + 15) & ~(size_t)15;
    if (_bootstrap_used + size > BOOTSTRAP_BUF_SIZE) return NULL;
    void* p = _bootstrap_buf + _bootstrap_used;
    _bootstrap_used += size;
    return p;
}

static int _in_bootstrap(void* ptr) {
    return (char*)ptr >= _bootstrap_buf &&
           (char*)ptr <  _bootstrap_buf + BOOTSTRAP_BUF_SIZE;
}

/* ── Constructor: resolve real symbols ─────────────────────── */
__attribute__((constructor))
static void _init(void) {
    if (real_malloc || _in_init) return;   /* also called lazily */
    _in_init = 1;

    /* dlsym itself may call malloc — those calls will hit our
     * malloc() below and use the bootstrap allocator. */
    real_malloc  = dlsym(RTLD_NEXT, "malloc");
    real_free    = dlsym(RTLD_NEXT, "free");
    real_realloc = dlsym(RTLD_NEXT, "realloc");
    real_calloc  = dlsym(RTLD_NEXT, "calloc");

    _in_init = 0;
    fprintf(stderr, "[MemAnalyzer/preload] LD_PRELOAD active — tracking malloc/free\n");
}

/* ── malloc ─────────────────────────────────────────────────── */
void* malloc(size_t size) {
    /* Other constructors may allocate before ours has run. */
    if (!real_malloc && !_in_init) _init();
    /* During init: bootstrap */
    if (_in_init || !real_malloc)
        return _bootstrap_malloc(size);

    void* p = real_malloc(_pad(size));
    return track_alloc(p, size);
}

/* ── free ───────────────────────────────────────────────────── */
void free(void* ptr) {
    if (!ptr) return;

    /* Pointers served by the bootstrap allocator are in static
     * memory — never pass them to real_free. */
    if (_in_bootstrap(ptr)) return;

    /* Note from spec: we don't receive the size here.
     * track_free() looks it up internally via _lookup_size(). */
    track_free(ptr);
    real_free(ptr);
}

/* ── calloc ─────────────────────────────────────────────────── */
void* calloc(size_t nmemb, size_t size) {
    if (!real_calloc && !_in_init) _init();
    /* calloc is tricky: dlsym("calloc") itself may call calloc,
     * causing infinite recursion. Use bootstrap during init. */
    if (_in_init || !real_calloc) {
        size_t total = nmemb * size;
        void*  p     = _bootstrap_malloc(total);
        if (p) memset(p, 0, total);
        return p;
    }

    if (size && nmemb > SIZE_MAX / size) return NULL;
    void* p = real_calloc(1, _pad(nmemb * size));
    return track_alloc(p, nmemb * size);
}

/* ── realloc ────────────────────────────────────────────────── */
void* realloc(void* ptr, size_t size) {
    if (!real_realloc) return NULL;

    /* realloc(NULL, size) == malloc(size) */
    if (!ptr) return malloc(size);

    /* realloc(ptr, 0) == free(ptr) — track it */
    if (size == 0) {
        free(ptr);
        return NULL;
    }

    /* Bootstrap pointers can't be passed to real_realloc —
     * allocate fresh and copy. */
    if (_in_bootstrap(ptr)) {
        void* np = malloc(size);
        if (np) {   /* don't read past the end of the bootstrap buffer */
            size_t avail = (size_t)(_bootstrap_buf + BOOTSTRAP_BUF_SIZE - (char*)ptr);
            memcpy(np, ptr, size < avail ? size : avail);
        }
        return np;
    }

    void* p = real_realloc(ptr, _pad(size));
    if (!p) return NULL;    /* old block is still live */

    track_free(ptr);
    return track_alloc(p, size);
}
