/* ============================================================
 * interceptor.c  —  MemAnalyzer --wrap Interceptor
 *
 * GCC's -Wl,--wrap=X linker flag rewrites every call to X in
 * the linked binary to __wrap_X at link time. The real symbol
 * is available as __real_X.
 *
 * Pointer invariant (critical):
 *   raw_ptr  = __real_malloc(ENGINE_RAW_SIZE(size))
 *   user_ptr = raw_ptr + CANARY_SIZE        ← returned to app
 *
 *   The shadow heap maps user_ptr back to raw_ptr; only the raw
 *   pointer is ever handed to __real_free.
 *
 * Re-entrancy:
 *   Thread-local _intercept_active prevents recursive entry
 *   while the engine itself is running.
 *
 * Link with:
 *   -Wl,--wrap=malloc,--wrap=free,--wrap=realloc,--wrap=calloc,
 *       --wrap=strdup,--wrap=strndup
 * ============================================================ */

#define _GNU_SOURCE
#include "mem_engine.h"
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* ── Real allocator symbols (injected by linker --wrap) ────── */
extern void* __real_malloc  (size_t);
extern void  __real_free    (void*);
extern void* __real_realloc (void*, size_t);
extern void* __real_calloc  (size_t, size_t);
extern char* __real_strdup  (const char*);
extern char* __real_strndup (const char*, size_t);

/* Thread-local re-entrancy guard */
static __thread int _intercept_active = 0;

__attribute__((constructor))
static void _register_release(void) { engine_set_release(__real_free); }

/* "malloc@function+0x1f". Needs -rdynamic for symbol names. */
static void _site(char* out, size_t n, const char* op, void* caller) {
    Dl_info info;
    if (dladdr(caller, &info) && info.dli_sname)
        snprintf(out, n, "%s@%.40s+0x%tx", op, info.dli_sname,
                 (char*)caller - (char*)info.dli_saddr);
    else
        snprintf(out, n, "%s@%p", op, caller);
}

static int _too_big(size_t size) {
    if (size <= SIZE_MAX - ENGINE_RAW_SIZE(0)) return 0;
    errno = ENOMEM;
    return 1;
}

static void* _tracked_alloc(size_t size, int zero, const char* op, void* caller) {
    if (_too_big(size)) return NULL;
    void* raw = __real_malloc(ENGINE_RAW_SIZE(size));
    if (!raw) return NULL;
    if (zero) memset(raw, 0, ENGINE_RAW_SIZE(size));

    _intercept_active = 1;
    char site[64];
    _site(site, sizeof(site), op, caller);
    void* user = engine_on_alloc(raw, size, site);
    _intercept_active = 0;
    return user;
}

#define CALLER __builtin_return_address(0)

void* __wrap_malloc(size_t size) {
    if (_intercept_active) return __real_malloc(size);
    return _tracked_alloc(size, 0, "malloc", CALLER);
}

void* __wrap_calloc(size_t nmemb, size_t size) {
    if (_intercept_active) return __real_calloc(nmemb, size);
    if (size && nmemb > SIZE_MAX / size) { errno = ENOMEM; return NULL; }
    return _tracked_alloc(nmemb * size, 1, "calloc", CALLER);
}

static void _tracked_free(void* user_ptr, void* caller) {
    _intercept_active = 1;
    char site[64];
    _site(site, sizeof(site), "free", caller);
    engine_on_free(user_ptr, site);
    _intercept_active = 0;
}

void __wrap_free(void* user_ptr) {
    if (!user_ptr) return;
    if (_intercept_active) { __real_free(user_ptr); return; }
    _tracked_free(user_ptr, CALLER);
}

void* __wrap_realloc(void* old_user, size_t new_size) {
    if (_intercept_active) return __real_realloc(old_user, new_size);
    if (!old_user) return _tracked_alloc(new_size, 0, "realloc", CALLER);
    if (new_size == 0) { _tracked_free(old_user, CALLER); return NULL; }

    size_t old_size;
    if (!engine_block_size(old_user, &old_size))
        return __real_realloc(old_user, new_size);   /* not ours */
    if (_too_big(new_size)) return NULL;

    void* raw = __real_malloc(ENGINE_RAW_SIZE(new_size));
    if (!raw) return NULL;                            /* old block still valid */

    _intercept_active = 1;
    char site[64];
    _site(site, sizeof(site), "realloc", CALLER);
    void* user = engine_on_realloc(old_user, raw, new_size, site);
    if (!user) __real_free(raw);
    _intercept_active = 0;
    return user;
}

/* libc's strdup allocates internally, bypassing --wrap=malloc. */
char* __wrap_strdup(const char* s) {
    if (_intercept_active) return __real_strdup(s);
    size_t len = strlen(s) + 1;
    char* p = _tracked_alloc(len, 0, "strdup", CALLER);
    if (p) memcpy(p, s, len);
    return p;
}

char* __wrap_strndup(const char* s, size_t n) {
    if (_intercept_active) return __real_strndup(s, n);
    size_t len = strnlen(s, n);
    char* p = _tracked_alloc(len + 1, 0, "strndup", CALLER);
    if (p) { memcpy(p, s, len); p[len] = '\0'; }
    return p;
}
