/* ============================================================
 * mem_engine.h  —  MemAnalyzer Introspection Engine v2
 *
 * Public API, configuration constants, and shared types.
 * Include this in engine/ files and in code that reads engine stats.
 * ============================================================ */
#ifndef MEM_ENGINE_H
#define MEM_ENGINE_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Version ────────────────────────────────────────────────── */
#define MEMANALYZER_VERSION_MAJOR 2
#define MEMANALYZER_VERSION_MINOR 0
#define MEMANALYZER_VERSION_PATCH 0
#define MEMANALYZER_VERSION "2.0.0"

/* ── Configuration (override with -DENGINE_MAX_ALLOCS=N etc.) ─ */
#ifndef ENGINE_MAX_ALLOCS
#  define ENGINE_MAX_ALLOCS      131072 /* blocks tracked at once */
#endif
#ifndef ENGINE_MAX_STACK_DEPTH
#  define ENGINE_MAX_STACK_DEPTH   16
#endif
#ifndef ENGINE_CANARY_VALUE
#  define ENGINE_CANARY_VALUE    0xDEADBEEFCAFEBABEULL
#endif
#ifndef ENGINE_CANARY_SIZE
#  define ENGINE_CANARY_SIZE     16    /* guard bytes before/after; keep a multiple of 16 */
#endif
#ifndef ENGINE_REDZONE_SIZE
#  define ENGINE_REDZONE_SIZE    128   /* slack after the tail canary, absorbs overruns */
#endif
#ifndef ENGINE_QUARANTINE_BLOCKS
#  define ENGINE_QUARANTINE_BLOCKS 256 /* freed blocks held back to catch late writes */
#endif
#define ENGINE_POISON_BYTE       0xDE
#define ENGINE_RAW_SIZE(n)       ((n) + 2 * ENGINE_CANARY_SIZE + ENGINE_REDZONE_SIZE)
#ifndef ENGINE_HASH_BUCKETS
#  define ENGINE_HASH_BUCKETS    1024  /* must be a power of 2 */
#endif
#ifndef ENGINE_JSON_PATH
#  define ENGINE_JSON_PATH       "memtrace.json"
#endif
#ifndef ENGINE_FLUSH_INTERVAL
#  define ENGINE_FLUSH_INTERVAL  1     /* fflush() every N events; 1 survives crashes */
#endif

/* ── Bug classification bitmask ─────────────────────────────── */
typedef enum {
    BUG_NONE           = 0,
    BUG_LEAK           = 1 << 0,  /* live at program exit              */
    BUG_USE_AFTER_FREE = 1 << 1,  /* access after free()               */
    BUG_DOUBLE_FREE    = 1 << 2,  /* free() called twice               */
    BUG_INVALID_FREE   = 1 << 3,  /* free() on untracked pointer       */
    BUG_OVERFLOW       = 1 << 4,  /* tail canary corrupted             */
    BUG_UNDERFLOW      = 1 << 5,  /* head canary corrupted             */
    BUG_REALLOC_LEAK   = 1 << 6,  /* realloc(ptr, 0) misuse            */
    BUG_STALE_REALLOC  = 1 << 7,  /* stale ptr used after block moved  */
} BugType;

/* ── Shadow-heap allocation record ─────────────────────────── */
typedef struct AllocRecord {
    void*    user_ptr;              /* pointer returned to caller        */
    void*    raw_ptr;               /* raw alloc (includes canary bytes) */
    size_t   user_size;             /* size requested by caller          */
    size_t   raw_size;              /* user_size + 2*CANARY_SIZE         */
    uint64_t alloc_ts_us;           /* CLOCK_MONOTONIC at alloc (µs)     */
    uint64_t free_ts_us;            /* CLOCK_MONOTONIC at free  (µs)     */
    int      freed;                 /* 0 = live, 1 = freed               */
    int      bug_flags;             /* BugType bitmask                   */
    uint32_t alloc_seq;             /* monotonic allocation sequence     */
    char     call_site[64];         /* "malloc", "calloc@file:line", etc */

    void*    stack[ENGINE_MAX_STACK_DEPTH]; /* raw backtrace at alloc    */
    int      stack_depth;

    struct AllocRecord* hash_next;  /* intrusive hash-chain              */
} AllocRecord;

/* ── Engine-wide aggregate statistics ──────────────────────── */
typedef struct {
    uint64_t total_allocs;
    uint64_t total_frees;
    uint64_t total_reallocs;
    uint64_t total_bytes_allocated;
    uint64_t total_bytes_freed;
    uint64_t peak_live_bytes;
    uint64_t current_live_bytes;
    uint64_t current_live_count;
    uint64_t bugs_detected;
    uint64_t canary_violations;
    uint64_t double_frees;
    uint64_t use_after_frees;
    uint64_t event_seq;             /* monotonic JSON event counter      */
    uint64_t untracked_allocs;      /* blocks missed: record pool full   */
} EngineStats;

/* ── Lightweight tracker (both --wrap and LD_PRELOAD paths) ─── */
void* track_alloc(void* ptr, size_t size); /* record alloc, return ptr  */
void  track_free (void* ptr);              /* look up size, record free  */

/* ── Full shadow-heap engine (--wrap path) ──────────────────── */
void engine_init    (void);           /* idempotent; safe to call early  */
void engine_shutdown(void);           /* destructor: final scan + JSON   */

/* The engine never calls free() itself: the interceptor supplies it. */
void engine_set_release(void (*release)(void*));

void* engine_on_alloc  (void* raw_ptr, size_t size, const char* site);
void  engine_on_free   (void* user_ptr, const char* site);
void* engine_on_realloc(void* old_user, void* new_raw,
                         size_t new_sz, const char* site);
/* 1 = user_ptr is a live tracked block; *size receives its size. */
int   engine_block_size(void* user_ptr, size_t* size);

AllocRecord* engine_find          (void* user_ptr);
void         engine_write_canaries(AllocRecord* rec);
int          engine_check_canaries(AllocRecord* rec); /* 1 = clean       */
void         engine_flush_json    (void);
EngineStats* engine_get_stats     (void);

#ifdef __cplusplus
}
#endif

#endif /* MEM_ENGINE_H */
