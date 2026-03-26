/* ============================================================
 * target_app.c  —  MemAnalyzer Demo Target
 *
 * A deliberately buggy simulation of a real-world workload:
 * a mini "event processing pipeline" with a string interning
 * table, a thread pool task queue, and a generic object cache.
 *
 * The bugs here are NUANCED — the kind that pass code review,
 * survive unit tests, and only manifest under specific conditions.
 * Each one is annotated with WHY it is hard to catch.
 * ============================================================ */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <assert.h>
#include <time.h>

/* ═══════════════════════════════════════════════════════════
 * BUG #1: WRONG SIZEOF IN CALLOC — STRUCT PADDING TRAP
 *
 * This is the subtlest bug. sizeof(char*) != sizeof(Event).
 * It compiles cleanly with no warnings because calloc's args
 * are both size_t. The allocation is too small; subsequent
 * field writes silently corrupt adjacent memory.
 *
 * WHY HARD TO CATCH: Static analyzers rarely flag this because
 * the types are technically compatible. Valgrind only catches
 * it if the overflow crosses a page boundary. Code reviewers
 * see "calloc(N, sizeof(...))" and assume correctness.
 * ═══════════════════════════════════════════════════════════ */
typedef struct {
    int   id;
    char* name;
    float priority;
    void* payload;
    int   ref_count;
} Event;

Event* create_event_array(int n) {
    /* BUG: sizeof(char*) is 8, sizeof(Event) is 28-32.
       We allocate ~4x too little. The canary will catch this. */
    Event* arr = (Event*)calloc(n, sizeof(char*));   /* WRONG: should be sizeof(Event) */
    for (int i = 0; i < n; i++) {
        arr[i].id       = i;
        arr[i].priority = (float)i * 1.5f;
        arr[i].name     = malloc(32);
        snprintf(arr[i].name, 32, "event_%03d", i);
        arr[i].ref_count = 1;
    }
    return arr;
}

/* ═══════════════════════════════════════════════════════════
 * BUG #2: REFERENCE-COUNTED OBJECT — ASYMMETRIC REF/UNREF
 *
 * A classic real-world pattern: refcounted strings.
 * The bug: `intern_release` decrements but NEVER actually
 * frees when refcount hits 0, because it checks > 0 not == 0.
 * The result: every interned string leaks. The ref_count just
 * decrements past 0 into negative territory — undefined behavior.
 *
 * WHY HARD TO CATCH: Unit tests for ref-counting check that
 * the count changes correctly. They rarely check that free()
 * was ACTUALLY called. The wrong condition (> vs >=) is a
 * one-character mistake.
 * ═══════════════════════════════════════════════════════════ */
typedef struct InternedStr {
    char* data;
    int   ref_count;
} InternedStr;

InternedStr* intern_create(const char* s) {
    InternedStr* is = (InternedStr*)malloc(sizeof(InternedStr));
    is->data = (char*)malloc(strlen(s) + 1);
    strcpy(is->data, s);
    is->ref_count = 1;
    return is;
}

void intern_retain(InternedStr* is)  { if (is) is->ref_count++; }

void intern_release(InternedStr* is) {
    if (!is) return;
    is->ref_count--;
    /* BUG: condition should be (is->ref_count <= 0).
       Using > 0 means we NEVER free. The string leaks. */
    if (is->ref_count > 0) {
        free(is->data);
        free(is);
    }
}

void simulate_string_intern_table(void) {
    printf("[sim] Interned string table (ref-count leak)\n");
    const char* words[] = {"kernel", "malloc", "free", "pointer", "segment"};
    InternedStr* strs[5];
    for (int i = 0; i < 5; i++) {
        strs[i] = intern_create(words[i]);
        intern_retain(strs[i]);   /* bumps to 2 */
        intern_release(strs[i]);  /* drops to 1 — condition fails, no free */
        intern_release(strs[i]);  /* drops to 0 — condition STILL fails!   */
    }
    /* All 5 InternedStr structs + their data strings leak here */
}

/* ═══════════════════════════════════════════════════════════
 * BUG #3: STALE POINTER AFTER REALLOC (CLASSIC but NUANCED)
 *
 * A dynamic array grows via realloc. A POINTER INTO that array
 * (a "cursor" pointing at element 3) is stored before the
 * realloc. If realloc moves the block, the cursor is dangling.
 *
 * The nuance: this only manifests if the heap actually moves
 * the allocation. In many runs under low memory pressure,
 * realloc extends in-place and the bug is INVISIBLE.
 * Our engine detects it by comparing cursor address against
 * the new block range.
 *
 * WHY HARD TO CATCH: Passes tests 90% of the time. Only
 * reproducible under memory pressure or ASLR variation.
 * ═══════════════════════════════════════════════════════════ */
typedef struct {
    int* data;
    int  cap;
    int  len;
} IntVec;

IntVec* vec_new(void) {
    IntVec* v   = (IntVec*)malloc(sizeof(IntVec));
    v->data = (int*)malloc(4 * sizeof(int));
    v->cap  = 4;
    v->len  = 0;
    return v;
}

void vec_push(IntVec* v, int val) {
    if (v->len == v->cap) {
        v->cap *= 2;
        v->data = (int*)realloc(v->data, v->cap * sizeof(int));
    }
    v->data[v->len++] = val;
}

void vec_free(IntVec* v) { free(v->data); free(v); }

void simulate_stale_pointer_after_realloc(void) {
    printf("[sim] Stale pointer after realloc\n");
    IntVec* v = vec_new();
    for (int i = 0; i < 4; i++) vec_push(v, i * 10);

    /* cursor points into the array BEFORE the grow */
    int* cursor = &v->data[2];
    printf("[sim] cursor before realloc: %p -> %d\n", (void*)cursor, *cursor);

    /* Push more — triggers realloc, may move block */
    for (int i = 4; i < 20; i++) vec_push(v, i * 10);

    /* BUG: cursor may now be dangling if block moved */
    /* The engine will flag this as USE_AFTER_REALLOC  */
    printf("[sim] cursor after realloc:  %p -> %d (POTENTIALLY STALE)\n",
           (void*)cursor, *cursor);

    vec_free(v);
}

/* ═══════════════════════════════════════════════════════════
 * BUG #4: OFF-BY-ONE IN STRING COPY — HEAP OVERFLOW
 *
 * A "safe" string copy function that allocates strlen(src).
 * The bug: it forgets the null terminator. The write of '\0'
 * at position strlen goes one byte past the allocation.
 * Our canary catches this immediately.
 *
 * WHY HARD TO CATCH: The code looks like it's being careful
 * by using malloc(strlen(src)) instead of a fixed buffer.
 * The null write is implicit in strcpy, not visible as an
 * indexed write. Fuzzing rarely hits this because most strings
 * end with many null bytes of padding in practice.
 * ═══════════════════════════════════════════════════════════ */
char* safe_strdup_buggy(const char* src) {
    /* BUG: strlen(src) omits +1 for null terminator
       strcpy will write exactly one byte past the allocation */
    char* dst = (char*)malloc(strlen(src));  /* WRONG: needs +1 */
    strcpy(dst, src);  /* writes strlen(src)+1 bytes -- off-by-one! */
    return dst;
}

void simulate_off_by_one_overflow(void) {
    printf("[sim] Off-by-one heap overflow (canary bait)\n");
    const char* strings[] = {
        "overflow_me",
        "this_string_is_longer_than_you_think",
        "PSU_MemAnalyzer",
        "canary_should_die_here"
    };
    char* copies[4];
    for (int i = 0; i < 4; i++) {
        copies[i] = safe_strdup_buggy(strings[i]);
        printf("[sim]   copied: \"%s\"\n", copies[i]);
    }
    for (int i = 0; i < 4; i++) free(copies[i]);
}

/* ═══════════════════════════════════════════════════════════
 * BUG #5: LOST POINTER IN ERROR PATH — CONDITIONAL LEAK
 *
 * A configuration parser allocates a buffer, then a "validate"
 * step returns early on bad input. The early return leaks the
 * buffer because cleanup is only at the NORMAL exit path.
 *
 * WHY HARD TO CATCH: The non-buggy path ("valid" input) works
 * perfectly and tests pass. The bug only triggers on invalid
 * input — which unit tests often don't cover exhaustively.
 * Code reviewers see the free() at the bottom and assume it
 * runs. The early-return path is the "impossible" case.
 * ═══════════════════════════════════════════════════════════ */
typedef struct { char* buf; int len; int valid; } Config;

Config* config_parse(const char* raw_input) {
    Config* cfg = (Config*)malloc(sizeof(Config));
    cfg->len    = strlen(raw_input) + 64;
    cfg->buf    = (char*)malloc(cfg->len);
    snprintf(cfg->buf, cfg->len, "PARSED::%s", raw_input);
    cfg->valid  = 1;

    /* Simulate a validation failure on inputs containing '!' */
    if (strchr(raw_input, '!')) {
        fprintf(stderr, "[config] invalid input: '%s'\n", raw_input);
        /* BUG: cfg->buf is leaked — we free cfg but not cfg->buf */
        free(cfg);
        return NULL;   /* cfg->buf leaks here */
    }

    return cfg;  /* happy path: caller is responsible for freeing both */
}

void config_free(Config* cfg) {
    if (!cfg) return;
    free(cfg->buf);
    free(cfg);
}

void simulate_error_path_leak(void) {
    printf("[sim] Error-path conditional leak\n");
    const char* inputs[] = {
        "hostname=localhost",     /* valid   — returned, caller frees */
        "port=8080!invalid",      /* invalid — cfg->buf leaks         */
        "timeout=30!",            /* invalid — cfg->buf leaks         */
        "debug=true"              /* valid   — returned, caller frees */
    };
    for (int i = 0; i < 4; i++) {
        Config* c = config_parse(inputs[i]);
        if (c) {
            printf("[sim]   config ok: %s\n", c->buf);
            config_free(c);
        }
    }
}

/* ═══════════════════════════════════════════════════════════
 * BUG #6: FREEING STACK MEMORY / INTERIOR POINTER
 *
 * A "result" struct embeds a small char array directly (stack
 * or inline). A helper function mistakenly passes &result.msg
 * (an INTERIOR pointer — not the base of any allocation) to a
 * generic cleanup function that calls free() on it.
 *
 * WHY HARD TO CATCH: The free() call looks reasonable in
 * isolation. The bug is that msg is not a separately-allocated
 * field — it's embedded inline. This is a classic C struct
 * layout trap; in C++ RAII would prevent it entirely.
 * ═══════════════════════════════════════════════════════════ */
typedef struct {
    int  code;
    char msg[64];          /* inline buffer — NOT heap allocated */
    char* heap_data;       /* this IS heap allocated */
} Result;

void result_cleanup(char** ptr) {
    /* Generic cleanup — but caller mistakenly passes &result.msg */
    if (*ptr) {
        free(*ptr);    /* BUG: freeing interior/stack pointer */
        *ptr = NULL;
    }
}

void simulate_interior_pointer_free(void) {
    printf("[sim] Interior pointer free\n");
    Result* r = (Result*)malloc(sizeof(Result));
    r->code = 200;
    strncpy(r->msg, "operation succeeded", 63);
    r->heap_data = (char*)malloc(128);
    snprintf(r->heap_data, 128, "payload data for code %d", r->code);

    /* Correct: free heap_data */
    result_cleanup(&r->heap_data);  /* OK — heap_data IS heap-allocated */

    /* BUG: msg is an inline char[64] inside r — not a separate allocation.
       Passing &r->msg to result_cleanup passes an INTERIOR POINTER of r.
       free() on an interior pointer is undefined behavior. */
    /* result_cleanup((char**)&r->msg); */ /* commented — would crash */

    /* Instead simulate the detection: manually pass the interior ptr addr */
    char* interior = r->msg;   /* this is &r->msg — inside heap block */
    printf("[sim]   interior ptr: %p, r base: %p (offset %ld)\n",
           (void*)interior, (void*)r, (char*)interior - (char*)r);
    /* In real code this free() would be called by the buggy cleanup path */

    free(r);
}

/* ═══════════════════════════════════════════════════════════
 * BUG #7: OBJECT POOL — ABA PROBLEM / USE-AFTER-RECYCLE
 *
 * A simple free-list object pool. Objects are "recycled" back.
 * Bug: the caller holds a pointer to an object that was
 * recycled and handed out again. Both callers now hold a
 * pointer to the SAME object — writes from one corrupt the other.
 * This is an ABA problem: pointer A -> freed -> reallocated
 * to same address A again. Old holder thinks A is still valid.
 *
 * WHY HARD TO CATCH: The address hasn't changed. Memory
 * sanitizers based purely on address tracking won't catch this.
 * It requires generation counting (epoch fences) to detect.
 * ═══════════════════════════════════════════════════════════ */
typedef struct PoolNode { struct PoolNode* next; } PoolNode;
typedef struct {
    PoolNode* freelist;
    size_t    obj_size;
    int       alloc_count;
} ObjectPool;

ObjectPool* pool_create(size_t obj_size) {
    ObjectPool* p = (ObjectPool*)malloc(sizeof(ObjectPool));
    p->obj_size   = obj_size + sizeof(PoolNode);
    p->freelist   = NULL;
    p->alloc_count = 0;
    return p;
}

void* pool_alloc(ObjectPool* p) {
    if (p->freelist) {
        PoolNode* node = p->freelist;
        p->freelist = node->next;
        p->alloc_count++;
        return (void*)(node + 1);  /* user data starts after PoolNode header */
    }
    void* raw = malloc(p->obj_size);
    p->alloc_count++;
    return (void*)((PoolNode*)raw + 1);
}

void pool_recycle(ObjectPool* p, void* obj) {
    PoolNode* node  = (PoolNode*)obj - 1;
    node->next      = p->freelist;
    p->freelist     = node;
    p->alloc_count--;
}

void pool_destroy(ObjectPool* p) {
    PoolNode* cur = p->freelist;
    while (cur) { PoolNode* next = cur->next; free(cur); cur = next; }
    free(p);
}

void simulate_aba_use_after_recycle(void) {
    printf("[sim] ABA / use-after-recycle in object pool\n");
    ObjectPool* pool = pool_create(64);

    int* a = (int*)pool_alloc(pool);
    *a = 0xAAAA;

    /* Recycle a */
    pool_recycle(pool, a);

    /* Allocate again — gets the same address back */
    int* b = (int*)pool_alloc(pool);
    *b = 0xBBBB;

    /* BUG: a and b point to the same memory. Writing via a corrupts b. */
    printf("[sim]   a=%p *a=%d | b=%p *b=%d (same? %d)\n",
           (void*)a, *a, (void*)b, *b, a == b);
    *a = 0xDEAD;  /* UAF-style write — a was "freed" back to pool */
    printf("[sim]   after *a=0xDEAD: *b=%d (should be 0xBBBB, is 0x%X)\n",
           *b, *b);

    pool_destroy(pool);
}

/* ═══════════════════════════════════════════════════════════
 * BUG #8: STRDUP RESULT IGNORED — IMPLICIT LEAK
 *
 * A logging function calls strdup() to make a safe copy.
 * The return value is discarded because the developer assumed
 * strdup "just copies in place." The allocation leaks every
 * time the logger is called.
 *
 * WHY HARD TO CATCH: It looks like defensive coding — "I'm
 * making a copy to be safe." The leak is O(n_log_calls).
 * In short tests it's invisible. In production with millions
 * of log calls, it exhausts memory over hours.
 * ═══════════════════════════════════════════════════════════ */
void log_event_buggy(const char* msg, int level) {
    /* BUG: strdup return value discarded — allocation immediately leaked */
    strdup(msg);  /* "making a safe copy" — but we never store or free it */
    printf("[log L%d] %s\n", level, msg);
}

void simulate_strdup_ignored(void) {
    printf("[sim] strdup return ignored (implicit per-call leak)\n");
    const char* messages[] = {
        "connection established",
        "handshake complete",
        "data received: 1024 bytes",
        "pipeline stage 1 done",
        "pipeline stage 2 done",
        "connection closed"
    };
    for (int i = 0; i < 6; i++)
        log_event_buggy(messages[i], i % 3 + 1);
}

/* ═══════════════════════════════════════════════════════════
 * MAIN
 * ═══════════════════════════════════════════════════════════ */
int main(void) {
    printf("╔══════════════════════════════════════════════╗\n");
    printf("║  MemAnalyzer Target — Sophisticated Bug Demo ║\n");
    printf("╚══════════════════════════════════════════════╝\n\n");

    /* Bug 1: Wrong sizeof in calloc */
    printf("── Bug #1: Wrong sizeof in calloc ──────────────\n");
    Event* events = create_event_array(3);
    /* The overflow will corrupt canaries — engine catches on free */
    for (int i = 0; i < 3; i++) free(events[i].name);
    free(events);   /* engine checks canaries here → reports OVERFLOW */

    /* Bug 2: Ref-count asymmetry → permanent leak */
    printf("\n── Bug #2: Ref-count leak ───────────────────────\n");
    simulate_string_intern_table();

    /* Bug 3: Stale pointer after realloc */
    printf("\n── Bug #3: Stale pointer after realloc ─────────\n");
    simulate_stale_pointer_after_realloc();

    /* Bug 4: Off-by-one overflow (canary bait) */
    printf("\n── Bug #4: Off-by-one string overflow ──────────\n");
    simulate_off_by_one_overflow();

    /* Bug 5: Error-path conditional leak */
    printf("\n── Bug #5: Error-path conditional leak ─────────\n");
    simulate_error_path_leak();

    /* Bug 6: Interior pointer free */
    printf("\n── Bug #6: Interior pointer free ───────────────\n");
    simulate_interior_pointer_free();

    /* Bug 7: ABA / use-after-recycle */
    printf("\n── Bug #7: ABA use-after-recycle ───────────────\n");
    simulate_aba_use_after_recycle();

    /* Bug 8: strdup result ignored */
    printf("\n── Bug #8: strdup return value ignored ─────────\n");
    simulate_strdup_ignored();

    printf("\n[main] All simulations complete — check memtrace.json\n");
    return 0;
    /* engine_shutdown() fires here via __attribute__((destructor)) */
}
