/* mm.c — page frames, page tables and a guarded kmalloc.
 *
 * Each object gets pages of its own in a heap window at 1 GiB:
 *
 *   | guard (unmapped) | ... padding | head canary | object | slack | guard |
 *
 * The object is pushed against the end of its pages, so an overrun
 * reaches the guard page at once. kfree() poisons the object and
 * unmaps its pages, and that virtual range is never handed out again,
 * so a later access faults. The MMU does the detecting; the fault
 * handler names the bug, maps the page back and lets the instruction
 * run again. (Linux's KFENCE works on the same idea.) */
#include "kernel.h"

#define HEAP_BASE    0x40000000ull          /* PDPT entry 1          */
#define HEAP_TABLES  8                      /* 8 x 2 MiB of window   */
#define HEAP_PAGES   (HEAP_TABLES * 512u)
#define FRAMES       1024                   /* 4 MiB of "RAM"        */
#define MAX_OBJECTS  256
#define MAX_OBJ_PAGES 4
#define QUARANTINE   32                     /* freed objects keeping frames */
#define CANARY       16
#define CANARY_BYTE  0xC5
#define POISON_BYTE  0xDE

#define PTE_FLAGS    3ull                   /* present | writable    */

#define BUG_LEAK            0x01
#define BUG_USE_AFTER_FREE  0x02
#define BUG_DOUBLE_FREE     0x04
#define BUG_INVALID_FREE    0x08
#define BUG_OVERFLOW        0x10
#define BUG_UNDERFLOW       0x20

extern uint64_t pdpt[512];                  /* built in boot.S       */

static uint64_t heap_pd[512]  __attribute__((aligned(PAGE_SIZE)));
static uint64_t heap_pt[HEAP_PAGES] __attribute__((aligned(PAGE_SIZE)));
static uint8_t  frames[FRAMES][PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static uint16_t free_frames[FRAMES];
static int      free_frame_count;

struct object {
    uint64_t base;                  /* first mapped page             */
    uint64_t user;
    size_t   size;
    int      pages;
    int      freed;
    int      bugs;
    const char* site;
    uint16_t frame[MAX_OBJ_PAGES];
    int      has_frames;
};

static struct object objects[MAX_OBJECTS];
static int object_count;
static int quarantine_next;                 /* oldest freed object   */
static struct object* quarantine[QUARANTINE];
static uint64_t next_page = 1;              /* page 0 is a guard     */

static struct {
    uint64_t allocs, frees, bytes_allocated, bytes_freed, peak, live, live_count;
    uint64_t bugs, canary, double_frees, uaf, seq;
} st;

/* ── Trace ─────────────────────────────────────────────────── */
static void field(const char* name, uint64_t v) {
    trace(",\""); trace(name); trace("\":"); trace_u64(v);
}

/* Writes one event line. `detail` may be followed by a hex RIP. */
static void emit(const char* type, const char* bug, uint64_t addr, size_t size,
                 const char* site, int bugs, const char* detail, uint64_t rip) {
    static int events;
    if (events++) trace(",\n");
    st.seq++;
    trace("    {\"type\":\""); trace(type); trace("\"");
    field("seq", st.seq);
    field("ts", st.seq * 10);
    trace(",\"addr\":\""); trace_hex(addr); trace("\"");
    field("size", size);
    trace(",\"site\":\""); trace(site); trace("\"");
    field("bugs", (uint64_t)bugs);
    if (bug) {
        trace(",\"bug\":\""); trace(bug); trace("\",\"detail\":\"");
        trace(detail);
        if (rip) { trace(", rip="); trace_hex(rip); }
        trace("\"");
        st.bugs++;
        console("[mm] "); console(bug); console(" in "); console(site);
        console(": "); console(detail); console("\n");
    }
    field("live_bytes", st.live);
    field("live_count", st.live_count);
    trace("}");
}

/* ── Page frames and page tables ───────────────────────────── */
static void invlpg(uint64_t va) {
    __asm__ volatile("invlpg (%0)" : : "r"(va) : "memory");
}

static void map_page(uint64_t va, const void* frame) {
    heap_pt[(va - HEAP_BASE) / PAGE_SIZE] = (uint64_t)frame | PTE_FLAGS;
    invlpg(va);
}

static void unmap_page(uint64_t va) {
    heap_pt[(va - HEAP_BASE) / PAGE_SIZE] = 0;
    invlpg(va);
}

static int frame_alloc(void) {
    return free_frame_count ? free_frames[--free_frame_count] : -1;
}

static void release_frames(struct object* o) {
    if (!o->has_frames) return;
    for (int i = 0; i < o->pages; i++) {
        unmap_page(o->base + (uint64_t)i * PAGE_SIZE);  /* a fault may have remapped it */
        free_frames[free_frame_count++] = o->frame[i];
    }
    o->has_frames = 0;
}

void mm_init(void) {
    for (int i = 0; i < HEAP_TABLES; i++)
        heap_pd[i] = (uint64_t)&heap_pt[i * 512] | PTE_FLAGS;
    pdpt[HEAP_BASE >> 30] = (uint64_t)heap_pd | PTE_FLAGS;
    for (int i = 0; i < FRAMES; i++) free_frames[i] = (uint16_t)i;
    free_frame_count = FRAMES;
}

/* ── kmalloc / kfree ───────────────────────────────────────── */
static void fill(uint64_t from, uint64_t to, uint8_t v) {
    for (volatile uint8_t* p = (uint8_t*)from; p < (uint8_t*)to; p++) *p = v;
}

static int intact(uint64_t from, uint64_t to) {
    for (uint64_t a = from; a < to; a++)
        if (*(volatile uint8_t*)a != CANARY_BYTE) return 0;
    return 1;
}

void* kmalloc_at(size_t size, const char* site) {
    if (size == 0 || size > MAX_OBJ_PAGES * PAGE_SIZE - 2 * CANARY) return 0;
    size_t rounded = (size + 15) & ~(size_t)15;
    int pages = (int)((rounded + CANARY + PAGE_SIZE - 1) / PAGE_SIZE);
    if (object_count == MAX_OBJECTS || free_frame_count < pages ||
        next_page + pages + 1 > HEAP_PAGES)
        return 0;

    struct object* o = &objects[object_count++];
    o->base = HEAP_BASE + next_page * PAGE_SIZE;
    next_page += (uint64_t)pages + 1;           /* +1: guard page */
    o->pages = pages;
    o->size = size;
    o->site = site;
    for (int i = 0; i < pages; i++) {
        o->frame[i] = (uint16_t)frame_alloc();
        map_page(o->base + (uint64_t)i * PAGE_SIZE, frames[o->frame[i]]);
    }
    o->has_frames = 1;

    uint64_t end = o->base + (uint64_t)pages * PAGE_SIZE;
    o->user = end - rounded;
    fill(o->user - CANARY, o->user, CANARY_BYTE);
    fill(o->user + size, end, CANARY_BYTE);     /* slack up to the guard */

    st.allocs++;
    st.bytes_allocated += size;
    st.live += size;
    st.live_count++;
    if (st.live > st.peak) st.peak = st.live;
    emit("ALLOC", 0, o->user, size, site, 0, 0, 0);
    return (void*)o->user;
}

static struct object* find(uint64_t user) {
    for (int i = 0; i < object_count; i++)
        if (objects[i].user == user) return &objects[i];
    return 0;
}

static void check_canaries(struct object* o) {
    uint64_t end = o->base + (uint64_t)o->pages * PAGE_SIZE;
    if (!(o->bugs & BUG_UNDERFLOW) && !intact(o->user - CANARY, o->user)) {
        o->bugs |= BUG_UNDERFLOW;
        st.canary++;
        emit("BUG", "UNDERFLOW", o->user, o->size, o->site, o->bugs,
             "head canary overwritten", 0);
    }
    if (!(o->bugs & BUG_OVERFLOW) && !intact(o->user + o->size, end)) {
        o->bugs |= BUG_OVERFLOW;
        st.canary++;
        emit("BUG", "OVERFLOW", o->user, o->size, o->site, o->bugs,
             "tail canary overwritten", 0);
    }
}

void kfree_at(void* ptr, const char* site) {
    if (!ptr) return;
    struct object* o = find((uint64_t)ptr);
    if (!o) {
        emit("BUG", "INVALID_FREE", (uint64_t)ptr, 0, site, BUG_INVALID_FREE,
             "not the start of a kmalloc object", 0);
        return;
    }
    if (o->freed) {
        o->bugs |= BUG_DOUBLE_FREE;
        st.double_frees++;
        emit("BUG", "DOUBLE_FREE", o->user, o->size, o->site, o->bugs,
             "object already freed", 0);
        return;
    }
    check_canaries(o);
    o->freed = 1;
    st.frees++;
    st.bytes_freed += o->size;
    st.live -= o->size;
    st.live_count--;
    fill(o->user, o->user + o->size, POISON_BYTE);
    for (int i = 0; i < o->pages; i++)
        unmap_page(o->base + (uint64_t)i * PAGE_SIZE);
    emit("FREE", 0, o->user, o->size, site, o->bugs, 0, 0);

    /* Frames are reused only after a while; the addresses never are. */
    if (quarantine[quarantine_next]) release_frames(quarantine[quarantine_next]);
    quarantine[quarantine_next] = o;
    quarantine_next = (quarantine_next + 1) % QUARANTINE;
}

/* ── Page fault ────────────────────────────────────────────── */
static uint8_t scratch[PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));

void page_fault(uint64_t error, uint64_t rip) {
    uint64_t addr;
    __asm__ volatile("mov %%cr2, %0" : "=r"(addr));
    int write = (error & 2) != 0;
    uint64_t page = addr & ~(uint64_t)(PAGE_SIZE - 1);

    for (int i = 0; i < object_count; i++) {
        struct object* o = &objects[i];
        uint64_t end = o->base + (uint64_t)o->pages * PAGE_SIZE;

        if (o->freed && addr >= o->base && addr < end) {
            o->bugs |= BUG_USE_AFTER_FREE;
            st.uaf++;
            emit("BUG", "USE_AFTER_FREE", o->user, o->size, o->site, o->bugs,
                 write ? "write to a freed object" : "read of a freed object", rip);
            /* Let the instruction finish, on the old frame if we still
             * have it and on a scratch page otherwise. */
            for (int p = 0; p < o->pages; p++)
                map_page(o->base + (uint64_t)p * PAGE_SIZE,
                         o->has_frames ? frames[o->frame[p]] : scratch);
            return;
        }
        if (!o->freed && page == end) {             /* guard after  */
            o->bugs |= BUG_OVERFLOW;
            st.canary++;
            emit("BUG", "OVERFLOW", o->user, o->size, o->site, o->bugs,
                 write ? "write into the guard page" : "read into the guard page", rip);
            map_page(page, scratch);
            return;
        }
    }
    console("PANIC: unexpected page fault\n");
    power_off(1);
}

/* ── Final report ──────────────────────────────────────────── */
void mm_report(void) {
    for (int i = 0; i < object_count; i++) {
        struct object* o = &objects[i];
        if (o->freed) continue;
        check_canaries(o);
        o->bugs |= BUG_LEAK;
        emit("BUG", "LEAK", o->user, o->size, o->site, o->bugs,
             "still allocated at shutdown", 0);
    }
    trace("\n  ],\n  \"stats\": {\"total_reallocs\":0");
    field("total_allocs", st.allocs);
    field("total_frees", st.frees);
    field("total_bytes_allocated", st.bytes_allocated);
    field("total_bytes_freed", st.bytes_freed);
    field("peak_live_bytes", st.peak);
    field("current_live_bytes", st.live);
    field("current_live_count", st.live_count);
    field("bugs_detected", st.bugs);
    field("canary_violations", st.canary);
    field("double_frees", st.double_frees);
    field("use_after_frees", st.uaf);
    field("untracked_allocs", 0);
    field("guard_mode", 1);
    field("kernel", 1);
    trace("}\n}\n");
}
