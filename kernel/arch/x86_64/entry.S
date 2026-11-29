/*
 * EchOS — x86_64 kernel entry point.
 *
 * Limine hands control here in 64-bit long mode with paging enabled, a
 * flat GDT loaded and interrupts masked. We install our own stack and
 * call into C.
 */

.section .text.entry, "ax"
.global _start
.type _start, @function
_start:
    cli
    lea     stack_top(%rip), %rsp
    xor     %rbp, %rbp
    call    kmain

1:  cli
    hlt
    jmp     1b
.size _start, . - _start

.section .bss, "aw", @nobits
.align 16
stack_bottom:
    .skip 65536
stack_top:

/* No executable stack: keeps the linked image free of a GNU_STACK warning. */
.section .note.GNU-stack, "", @progbits
