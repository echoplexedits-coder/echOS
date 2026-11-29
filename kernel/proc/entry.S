/*
 * EchOS — leaving ring 0 (Milestone 7).
 *
 * enter_user_mode() builds the frame iretq expects for a privilege change and
 * jumps to ring 3. Nothing comes back through here: the thread returns to the
 * kernel later through the IDT, on the stack RSP0 pointed at when it was
 * scheduled.
 *
 * The selectors are the user code/data descriptors from gdt.h with RPL 3
 * (0x23 and 0x1B). C code asserts those values against GDT_USER_CODE_SEL and
 * GDT_USER_DATA_SEL, so the two copies cannot drift apart silently.
 *
 *   rdi = entry point (must be mapped user + executable in this space)
 *   rsi = user stack pointer (must be mapped user + writable)
 */

.section .text
.global enter_user_mode
.type enter_user_mode, @function
enter_user_mode:
    /* iretq pops: rip, cs, rflags, rsp, ss - so push in the reverse order. */
    pushq $0x1B                  /* SS  = user data | 3 */
    pushq %rsi                   /* RSP = user stack top */
    pushq $0x202                 /* RFLAGS: IF set, reserved bit 1 */
    pushq $0x23                  /* CS  = user code | 3 */
    pushq %rdi                   /* RIP = entry point */
    iretq
.size enter_user_mode, . - enter_user_mode

/*
 * enter_user_mode_regs(struct user_regs *regs) -- resume an arbitrary user
 * context, used by fork() to start the child exactly where the parent was.
 *
 * The struct layout is in <echos/process.h>: 16 general registers (rax first,
 * r15 last), then rip and rflags. The iretq frame is pushed first, while r11
 * still holds the struct pointer, and the registers are loaded from the bottom
 * of the struct upwards; r11 itself is loaded last of all.
 */
.global enter_user_mode_regs
.type enter_user_mode_regs, @function
enter_user_mode_regs:
    movq %rdi, %r11

    pushq $0x1B                  /* SS  = user data | 3 */
    movq 56(%r11), %rax          /* saved user rsp      */
    pushq %rax
    movq 136(%r11), %rax         /* saved user rflags   */
    pushq %rax
    pushq $0x23                  /* CS  = user code | 3 */
    movq 128(%r11), %rax         /* saved user rip      */
    pushq %rax

    movq 0(%r11), %rax
    movq 8(%r11), %rbx
    movq 16(%r11), %rcx
    movq 24(%r11), %rdx
    movq 32(%r11), %rsi
    movq 40(%r11), %rdi
    movq 48(%r11), %rbp
    movq 64(%r11), %r8
    movq 72(%r11), %r9
    movq 80(%r11), %r10
    movq 96(%r11), %r12
    movq 104(%r11), %r13
    movq 112(%r11), %r14
    movq 120(%r11), %r15
    movq 88(%r11), %r11          /* last: this drops the struct pointer */
    iretq
.size enter_user_mode_regs, . - enter_user_mode_regs

.section .note.GNU-stack, "", @progbits
