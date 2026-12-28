/* main.c — interrupt table setup and a set of buggy "subsystems". */
#include "kernel.h"

/* ── Interrupt descriptor table ────────────────────────────── */
struct idt_entry {
    uint16_t offset_low, selector;
    uint8_t  ist, flags;
    uint16_t offset_mid;
    uint32_t offset_high, reserved;
} __attribute__((packed));

static struct idt_entry idt[32];
extern void page_fault_stub(void);

static void idt_init(void) {
    uint64_t handler = (uint64_t)page_fault_stub;
    idt[14] = (struct idt_entry){
        .offset_low = handler & 0xFFFF, .selector = 0x08, .flags = 0x8E,
        .offset_mid = (handler >> 16) & 0xFFFF,
        .offset_high = (uint32_t)(handler >> 32),
    };
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) idtr = {
        sizeof(idt) - 1, (uint64_t)idt,
    };
    __asm__ volatile("lidt %0" : : "m"(idtr));
}

/* ── Buggy subsystems ──────────────────────────────────────── */
#define SUBSYSTEM static __attribute__((noinline)) void

static void put(volatile char* to, const char* from, size_t n) {
    for (size_t i = 0; i < n; i++) to[i] = from[i];
}

SUBSYSTEM net_rx_init(void) {            /* leaks its second ring   */
    void* rx = kmalloc(2048);
    void* tx = kmalloc(2048);
    (void)tx;
    kfree(rx);
}

SUBSYSTEM fs_copy_name(void) {           /* no room for the NUL     */
    char* name = kmalloc(5);
    put(name, "vmlin", 6);
    kfree(name);
}

SUBSYSTEM dma_fill_ring(void) {          /* runs off the last page  */
    volatile uint32_t* ring = kmalloc(64 * sizeof(uint32_t));
    for (int i = 0; i <= 64; i++) ring[i] = 0xD0D0D0D0u;
    kfree((void*)ring);
}

SUBSYSTEM sched_reap_task(void) {        /* reads a dead task       */
    volatile int* task = kmalloc(128);
    task[0] = 42;
    kfree((void*)task);
    int pid = task[0];
    (void)pid;
}

SUBSYSTEM timer_cancel(void) {           /* writes a dead timer     */
    volatile int* timer = kmalloc(32);
    kfree((void*)timer);
    timer[2] = 1;
}

SUBSYSTEM tty_close(void) {
    void* buf = kmalloc(256);
    kfree(buf);
    kfree(buf);
}

SUBSYSTEM irq_unregister(void) {         /* frees an interior pointer */
    char* table = kmalloc(96);
    kfree(table + 32);
    kfree(table);
}

SUBSYSTEM slab_churn(void) {             /* well behaved            */
    void* p[24];
    for (int i = 0; i < 24; i++) p[i] = kmalloc(16u << (i % 5));
    for (int i = 0; i < 24; i += 2) kfree(p[i]);
    for (int i = 1; i < 24; i += 2) kfree(p[i]);
}

void kmain(void) {
    serial_init();
    console("memanalyzer kernel: long mode, paging on\n");
    trace("{\n  \"events\": [\n");
    idt_init();
    mm_init();

    net_rx_init();
    fs_copy_name();
    dma_fill_ring();
    sched_reap_task();
    timer_cancel();
    tty_close();
    irq_unregister();
    slab_churn();

    mm_report();
    console("memanalyzer kernel: done\n");
    power_off(0);
}
