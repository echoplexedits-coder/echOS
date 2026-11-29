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

/*
 * long echos_syscall4(long number, long a1, long a2, long a3, long a4)
 *
 * The fourth argument travels in r10, matching the x86_64 syscall ABI the
 * kernel's dispatcher reads (see <echos/abi.h>). mmap() needs four arguments.
 */
.global echos_syscall4
.type echos_syscall4, @function
echos_syscall4:
    movq %rdi, %rax              /* syscall number */
    movq %rsi, %rdi              /* argument 1 */
    movq %rdx, %rsi              /* argument 2 */
    movq %rcx, %rdx              /* argument 3 */
    movq %r8, %r10               /* argument 4 */
    int $0x80
    ret
.size echos_syscall4, . - echos_syscall4

.section .note.GNU-stack, "", @progbits
