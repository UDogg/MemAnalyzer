#ifndef KERNEL_H
#define KERNEL_H

#include <stddef.h>
#include <stdint.h>

#define PAGE_SIZE 4096u

/* serial.c */
void serial_init(void);
void console(const char* s);                 /* COM1: human log  */
void trace(const char* s);                   /* COM2: JSON trace */
void trace_u64(uint64_t v);
void trace_hex(uint64_t v);
__attribute__((noreturn)) void power_off(int failed);

/* mm.c */
void  mm_init(void);
void* kmalloc_at(size_t size, const char* site);
void  kfree_at(void* ptr, const char* site);
void  mm_report(void);                       /* leaks and stats  */

#define kmalloc(n) kmalloc_at((n), __func__)
#define kfree(p)   kfree_at((p), __func__)

#endif
