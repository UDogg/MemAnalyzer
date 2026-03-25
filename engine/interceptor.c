/* ============================================================
 * interceptor.c  —  MemAnalyzer --wrap Interceptor
 *
 * GCC's -Wl,--wrap=X linker flag rewrites every call to X in
 * the linked binary to __wrap_X at link time. The real symbol
 * is available as __real_X.
 *
 * Pointer invariant (critical):
 *   raw_ptr  = __real_malloc(size + 2 * CANARY_SIZE)
 *   user_ptr = raw_ptr + CANARY_SIZE        ← returned to app
 *
 *   __wrap_free must recover raw_ptr from the shadow heap
 *   before calling __real_free — never free the user_ptr.
 *
 * Re-entrancy:
 *   Thread-local _intercept_active prevents recursive entry
 *   when engine I/O (fprintf, fopen) itself calls malloc.
 *
 * Compile with:
 *   gcc ... -Wl,--wrap=malloc,--wrap=free,--wrap=realloc,\
 *              --wrap=calloc,--wrap=strdup,--wrap=strndup
 * ============================================================ */

#define _GNU_SOURCE
#include "mem_engine.h"
#include <stdio.h>
#include <string.h>
#include <errno.h>

/* ── Real allocator symbols (injected by linker --wrap) ────── */
extern void* __real_malloc  (size_t);
extern void  __real_free    (void*);
extern void* __real_realloc (void*, size_t);
extern void* __real_calloc  (size_t, size_t);
extern char* __real_strdup  (const char*);
extern char* __real_strndup (const char*, size_t);

/* Thread-local re-entrancy guard */
static __thread int _intercept_active = 0;

/* ── Lazy engine init ───────────────────────────────────────── */
/* engine_init() is idempotent; calling it from every wrapper
 * ensures the engine is ready even if __attribute__((constructor))
 * ordering is unpredictable in complex link scenarios.           */
static inline void _ensure_init(void) {
    extern int _engine_initialized(void);  /* weak check — see mem_engine.c */
    /* Use the flag directly; engine_init() checks _initialized internally */
    engine_init();
}

/* ── __wrap_malloc ──────────────────────────────────────────── */
void* __wrap_malloc(size_t size) {
    if (_intercept_active || size == 0)
        return __real_malloc(size);

    _ensure_init();

    /* Overflow guard: reject absurd sizes before adding canary space */
    if (size > (SIZE_MAX - 2 * ENGINE_CANARY_SIZE)) {
        errno = ENOMEM;
        return NULL;
    }

    void* raw = __real_malloc(size + 2 * ENGINE_CANARY_SIZE);
    if (!raw) return NULL;

    _intercept_active = 1;
    void* user = engine_on_alloc(raw, size, "malloc");
    _intercept_active = 0;
    return user;
}

/* ── __wrap_calloc ──────────────────────────────────────────── */
void* __wrap_calloc(size_t nmemb, size_t size) {
    if (_intercept_active || nmemb == 0 || size == 0)
        return __real_calloc(nmemb, size);

    _ensure_init();

    /* Multiplication overflow check */
    if (nmemb > SIZE_MAX / size) { errno = ENOMEM; return NULL; }
    size_t user_size = nmemb * size;
    if (user_size > (SIZE_MAX - 2 * ENGINE_CANARY_SIZE)) { errno = ENOMEM; return NULL; }

    void* raw = __real_malloc(user_size + 2 * ENGINE_CANARY_SIZE);
    if (!raw) return NULL;
    /* Zero the entire raw block (canaries will be overwritten) */
    memset(raw, 0, user_size + 2 * ENGINE_CANARY_SIZE);

    _intercept_active = 1;
    void* user = engine_on_alloc(raw, user_size, "calloc");
    _intercept_active = 0;
    return user;
}

/* ── __wrap_realloc ─────────────────────────────────────────── */
void* __wrap_realloc(void* old_user, size_t new_size) {
    if (!old_user)    return __wrap_malloc(new_size);
    if (new_size == 0) { __wrap_free(old_user); return NULL; }
    if (_intercept_active) return __real_realloc(old_user, new_size);

    _ensure_init();

    if (new_size > (SIZE_MAX - 2 * ENGINE_CANARY_SIZE)) { errno = ENOMEM; return NULL; }

    _intercept_active = 1;
    AllocRecord* rec = engine_find(old_user);
    _intercept_active = 0;

    void*  old_raw = rec ? rec->raw_ptr   : old_user;
    size_t old_sz  = rec ? rec->user_size : 0;

    void* new_raw = __real_realloc(old_raw, new_size + 2 * ENGINE_CANARY_SIZE);
    if (!new_raw) return NULL;   /* old block still valid per POSIX */

    _intercept_active = 1;
    void* new_user = engine_on_realloc(old_user, new_raw, old_sz, new_size, "realloc");
    _intercept_active = 0;
    return new_user;
}

/* ── __wrap_free ────────────────────────────────────────────── */
void __wrap_free(void* user_ptr) {
    if (!user_ptr) return;
    if (_intercept_active) { __real_free(user_ptr); return; }

    _ensure_init();

    _intercept_active = 1;
    AllocRecord* rec = engine_find(user_ptr);
    _intercept_active = 0;

    if (!rec) {
        /* Pointer not in shadow heap — could be pre-init or a system alloc.
         * Log it and free it directly (raw == user for untracked ptrs). */
        _intercept_active = 1;
        engine_on_free(user_ptr, "free/untracked");
        _intercept_active = 0;
        __real_free(user_ptr);
        return;
    }

    if (rec->freed) {
        /* Double-free: log only, never free twice */
        _intercept_active = 1;
        engine_on_free(user_ptr, "free/double");
        _intercept_active = 0;
        return;
    }

    void* raw_ptr = rec->raw_ptr;   /* MUST free raw, not user */

    _intercept_active = 1;
    engine_on_free(user_ptr, "free");
    _intercept_active = 0;

    __real_free(raw_ptr);
}

/* ── __wrap_strdup ──────────────────────────────────────────── */
/* strdup is not covered by --wrap=malloc because libc's internal
 * strdup may call its own malloc directly. We intercept it here. */
char* __wrap_strdup(const char* s) {
    if (!s || _intercept_active) return __real_strdup(s);

    _ensure_init();

    size_t len = strlen(s) + 1;  /* +1 for null terminator */
    char* p = (char*)__wrap_malloc(len);
    if (p) memcpy(p, s, len);
    return p;
}

/* ── __wrap_strndup ─────────────────────────────────────────── */
char* __wrap_strndup(const char* s, size_t n) {
    if (!s || _intercept_active) return __real_strndup(s, n);

    _ensure_init();

    size_t len = strnlen(s, n);
    char* p = (char*)__wrap_malloc(len + 1);
    if (p) { memcpy(p, s, len); p[len] = '\0'; }
    return p;
}
