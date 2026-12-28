/* 16550 UART output and QEMU's debug-exit device. */
#include "kernel.h"

#define COM1 0x3F8
#define COM2 0x2F8

static inline void outb(uint16_t port, uint8_t v) {
    __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static void uart_init(uint16_t port) {
    outb(port + 1, 0x00);           /* no interrupts     */
    outb(port + 3, 0x80);           /* divisor latch     */
    outb(port + 0, 0x01);           /* 115200 baud       */
    outb(port + 1, 0x00);
    outb(port + 3, 0x03);           /* 8N1               */
    outb(port + 2, 0xC7);           /* FIFO              */
}

static void uart_puts(uint16_t port, const char* s) {
    for (; *s; s++) {
        while (!(inb(port + 5) & 0x20)) { }
        outb(port, (uint8_t)*s);
    }
}

void serial_init(void) { uart_init(COM1); uart_init(COM2); }
void console(const char* s) { uart_puts(COM1, s); }
void trace(const char* s)   { uart_puts(COM2, s); }

static void trace_number(uint64_t v, unsigned base) {
    char buf[24];
    int i = sizeof(buf) - 1;
    buf[i] = '\0';
    do { buf[--i] = "0123456789abcdef"[v % base]; v /= base; } while (v);
    trace(buf + i);
}

void trace_u64(uint64_t v) { trace_number(v, 10); }
void trace_hex(uint64_t v) { trace("0x"); trace_number(v, 16); }

void power_off(int failed) {
    outb(0xF4, failed ? 1 : 0);     /* QEMU exits with (v << 1) | 1 */
    for (;;) __asm__ volatile("cli; hlt");
}
