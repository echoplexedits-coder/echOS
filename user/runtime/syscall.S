/*
 * EchOS — the raw system call trap.
 *
 * long echos_syscall3(long number, long a1, long a2, long a3)
 *
 * C argument registers arrive in rdi/rsi/rdx/rcx; the kernel's ABI wants the
 * number in rax and the three arguments in rdi/rsi/rdx. The trap is `int
 * 0x80`, the only gate the kernel installs with DPL 3.
 *
 * Everything the kernel needs to preserve is saved by its interrupt stub, so
 * no register has to be spilled here: rbx, rbp and r12-r15 are callee-saved
 * and simply not touched.
 */

.section .text
.global echos_syscall3
.type echos_syscall3, @function
echos_syscall3:
    movq %rdi, %rax              /* syscall number */
    movq %rsi, %rdi              /* argument 1 */
    movq %rdx, %rsi              /* argument 2 */
    movq %rcx, %rdx              /* argument 3 */
    int $0x80                    /* result comes back in rax */
    ret
.size echos_syscall3, . - echos_syscall3

.section .note.GNU-stack, "", @progbits
