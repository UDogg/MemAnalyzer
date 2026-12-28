/* boot.S — Multiboot entry, the switch to 64-bit long mode, and the
 * page-fault trampoline. The loader starts us in 32-bit protected mode
 * with paging off. */

.set MB_MAGIC, 0x1BADB002
.set MB_FLAGS, 0

.section .multiboot, "a"
.align 4
.long MB_MAGIC, MB_FLAGS, -(MB_MAGIC + MB_FLAGS)

.section .text
.code32
.global _start
_start:
    mov $stack_top, %esp

    /* Identity map the first 1 GiB with 2 MiB pages. */
    mov $pdpt, %eax
    or  $3, %eax                    /* present | writable */
    mov %eax, pml4
    mov $pd, %eax
    or  $3, %eax
    mov %eax, pdpt
    xor %ecx, %ecx
1:  mov %ecx, %eax
    shl $21, %eax
    or  $0x83, %eax                 /* present | writable | huge */
    mov %eax, pd(, %ecx, 8)
    inc %ecx
    cmp $512, %ecx
    jne 1b

    mov $pml4, %eax
    mov %eax, %cr3
    mov %cr4, %eax
    or  $0x20, %eax                 /* CR4.PAE */
    mov %eax, %cr4
    mov $0xC0000080, %ecx           /* EFER */
    rdmsr
    or  $0x100, %eax                /* EFER.LME */
    wrmsr
    mov %cr0, %eax
    or  $0x80010000, %eax           /* CR0.PG | CR0.WP */
    mov %eax, %cr0

    lgdt gdt_descriptor
    ljmp $0x08, $long_mode

.code64
long_mode:
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    mov $stack_top, %rsp
    call kmain
2:  cli
    hlt
    jmp 2b

/* Vector 14. The CPU has pushed SS, RSP, RFLAGS, CS, RIP, error code. */
.global page_fault_stub
page_fault_stub:
    push %rax
    push %rbx
    push %rcx
    push %rdx
    push %rsi
    push %rdi
    push %rbp
    push %r8
    push %r9
    push %r10
    push %r11
    push %r12
    push %r13
    push %r14
    push %r15
    mov 120(%rsp), %rdi             /* error code */
    mov 128(%rsp), %rsi             /* faulting RIP */
    cld
    sub $8, %rsp
    call page_fault
    add $8, %rsp
    pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %r11
    pop %r10
    pop %r9
    pop %r8
    pop %rbp
    pop %rdi
    pop %rsi
    pop %rdx
    pop %rcx
    pop %rbx
    pop %rax
    add $8, %rsp                    /* drop the error code */
    iretq                           /* retries the faulting instruction */

.section .rodata
.align 8
gdt:
    .quad 0
    .quad 0x00AF9A000000FFFF        /* 0x08: 64-bit code */
    .quad 0x00CF92000000FFFF        /* 0x10: data */
gdt_descriptor:
    .word . - gdt - 1
    .long gdt

.section .bss
.align 4096
.global pdpt
pml4: .skip 4096
pdpt: .skip 4096
pd:   .skip 4096
.align 16
      .skip 16384
stack_top:

.section .note.GNU-stack, "", @progbits
