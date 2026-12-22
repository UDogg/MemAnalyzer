/* ============================================================
 * tests/test_canary.c  —  Canary System Unit Tests
 *
 * Compile:
 *   gcc -g -o build/test_canary tests/test_canary.c \
 *       engine/mem_engine.c engine/interceptor.c \
 *       -Iengine -Wl,--wrap=malloc,--wrap=free,--wrap=realloc,--wrap=calloc,--wrap=strdup,--wrap=strndup \
 *       -lpthread -ldl -rdynamic
 *
 * Or just: make test
 * ============================================================ */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "mem_engine.h"

static int pass = 0, fail = 0;

#define TEST(desc, expr) do { \
    if (expr) { printf("  PASS  %s\n", desc); pass++; } \
    else       { printf("  FAIL  %s  [line %d]\n", desc, __LINE__); fail++; } \
} while(0)

/* ── Test 1: normal alloc + free, no bugs ──────────────────── */
static void test_clean_alloc(void) {
    printf("\n[1] Clean allocation and free\n");
    void* p = malloc(64);
    TEST("malloc returns non-NULL",   p != NULL);
    TEST("pointer usable",            memset(p, 0xAB, 64) == p);
    free(p);
    TEST("free completes without crash", 1);
}

/* ── Test 2: off-by-one — canary should catch it ───────────── */
static void test_overflow_detected(void) {
    printf("\n[2] Off-by-one overflow (canary bait)\n");
    /* Allocate exactly 8 bytes, write 9 — should corrupt tail canary */
    char* buf = (char*)malloc(8);
    TEST("alloc ok", buf != NULL);
    /* Write one byte past the allocation — hits the canary */
    buf[8] = 0x41;  /* overflow by 1 byte — engine detects at free() */
    uint64_t before = engine_get_stats()->canary_violations;
    free(buf);
    TEST("overflow counted", engine_get_stats()->canary_violations == before + 1);
}

/* ── Test 3: calloc zero-initialisation ────────────────────── */
static void test_calloc_zeroed(void) {
    printf("\n[3] calloc zero-initialisation\n");
    int* arr = (int*)calloc(16, sizeof(int));
    TEST("calloc returns non-NULL", arr != NULL);
    int all_zero = 1;
    for (int i = 0; i < 16; i++) if (arr[i] != 0) { all_zero = 0; break; }
    TEST("calloc memory is zero-initialised", all_zero);
    free(arr);
}

/* ── Test 4: realloc grows correctly ───────────────────────── */
static void test_realloc_grows(void) {
    printf("\n[4] realloc growth\n");
    int* v = (int*)malloc(4 * sizeof(int));
    TEST("initial alloc ok", v != NULL);
    for (int i = 0; i < 4; i++) v[i] = i;
    v = (int*)realloc(v, 16 * sizeof(int));
    TEST("realloc returns non-NULL", v != NULL);
    TEST("original data preserved",  v[0]==0 && v[1]==1 && v[2]==2 && v[3]==3);
    free(v);
}

/* ── Test 5: realloc(ptr, 0) treated as free ───────────────── */
static void test_realloc_zero(void) {
    printf("\n[5] realloc(ptr, 0) edge case\n");
    void* p = malloc(32);
    TEST("alloc ok", p != NULL);
    void* r = realloc(p, 0);
    /* POSIX: realloc(ptr,0) may return NULL or a unique pointer */
    TEST("realloc(ptr,0) does not crash", 1);
    if (r) free(r);
}

/* ── Test 6: NULL free is a no-op ──────────────────────────── */
static void test_free_null(void) {
    printf("\n[6] free(NULL) is a no-op\n");
    free(NULL);  /* must not crash */
    TEST("free(NULL) does not crash", 1);
}

/* ── Test 7: large allocation ──────────────────────────────── */
static void test_large_alloc(void) {
    printf("\n[7] Large allocation (1 MB)\n");
    size_t sz = 1 << 20;  /* 1 MB */
    char* big = (char*)malloc(sz);
    TEST("1 MB alloc succeeds", big != NULL);
    if (big) {
        memset(big, 0x5A, sz);
        TEST("1 MB memset ok", big[0] == 0x5A && big[sz-1] == 0x5A);
        free(big);
    }
}

/* ── Test 8: write after free, via realloc's old pointer ───── */
static void test_late_write_detected(void) {
    printf("\n[8] Write through a stale pointer\n");
    char* old = malloc(16);
    char* volatile stale = old;
    char* grown = realloc(old, 64);
    TEST("realloc moved the block", grown != stale);
    stale[3] = 'x';

    /* Push the block out of quarantine so it gets verified. */
    uint64_t before = engine_get_stats()->use_after_frees;
    for (int i = 0; i <= ENGINE_QUARANTINE_BLOCKS; i++) free(malloc(8));
    TEST("use-after-free counted",
         engine_get_stats()->use_after_frees == before + 1);
    free(grown);
}

static void test_double_free_detected(void) {
    printf("\n[9] Double free\n");
    void* volatile p = malloc(24);
    uint64_t before = engine_get_stats()->double_frees;
    free(p);
    free(p);
    TEST("double free counted, no crash",
         engine_get_stats()->double_frees == before + 1);
}

static void test_interior_free_detected(void) {
    printf("\n[10] Interior and stack pointer free\n");
    char* block = malloc(32);
    char local = 0;
    char* volatile inside = block + 4;
    char* volatile on_stack = &local;
    uint64_t before = engine_get_stats()->bugs_detected;
    free(inside);
    free(on_stack);
    TEST("both rejected, no crash",
         engine_get_stats()->bugs_detected == before + 2);
    free(block);
}

static void test_strdup_tracked(void) {
    printf("\n[11] strdup / strndup\n");
    uint64_t before = engine_get_stats()->total_allocs;
    char* a = strdup("hello");
    char* b = strndup("hello", 3);
    TEST("both tracked", engine_get_stats()->total_allocs == before + 2);
    TEST("contents correct", !strcmp(a, "hello") && !strcmp(b, "hel"));
    free(a);
    free(b);
}

static void test_pool_reuse(void) {
    printf("\n[12] Record pool is recycled\n");
    for (int i = 0; i < 3 * ENGINE_MAX_ALLOCS; i++) free(malloc(1));
    uint64_t before = engine_get_stats()->total_allocs;
    void* p = malloc(1);
    TEST("still tracked after many cycles",
         engine_get_stats()->total_allocs == before + 1);
    free(p);
}

int main(void) {
    printf("╔══════════════════════════════════════╗\n");
    printf("║  MemAnalyzer — Canary Test Suite     ║\n");
    printf("╚══════════════════════════════════════╝\n");

    test_clean_alloc();
    test_overflow_detected();
    test_calloc_zeroed();
    test_realloc_grows();
    test_realloc_zero();
    test_free_null();
    test_large_alloc();

    test_late_write_detected();
    test_double_free_detected();
    test_interior_free_detected();
    test_strdup_tracked();
    test_pool_reuse();

    printf("\n  ────────────────────────────────────\n");
    printf("  Results: %d passed  %d failed\n\n", pass, fail);
    return fail > 0 ? 1 : 0;
}
