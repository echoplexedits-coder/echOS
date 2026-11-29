/* EchOS — thread context switch (x86_64)
 *
 * void context_switch(struct thread *prev (rdi), struct thread *next (rsi))
 *
 * Called at a normal C call boundary, so only the callee-saved registers, the
 * stack pointer and the return address need saving. RFLAGS is saved as well:
 * a thread that is switched in from inside the timer handler must not inherit
 * the handler's "interrupts disabled" state.
 *
 * struct thread_context layout (see echos/thread.h):
 *   0 rbx   8 rbp  16 r12  24 r13  32 r14  40 r15
 *  48 rsp  56 rip  64 rflags
 */
.section .text
.global context_switch
.type context_switch, @function
context_switch:
    # The return address is prev's resume point.
    popq %rax
    movq %rax, 56(%rdi)

    pushfq
    popq %rax
    movq %rax, 64(%rdi)

    movq %rbx, 0(%rdi)
    movq %rbp, 8(%rdi)
    movq %r12, 16(%rdi)
    movq %r13, 24(%rdi)
    movq %r14, 32(%rdi)
    movq %r15, 40(%rdi)
    movq %rsp, 48(%rdi)

    # Adopt next's stack, then restore every register before IF can become 1.
    movq 48(%rsi), %rsp
    pushq 56(%rsi)      # rip
    pushq 64(%rsi)      # rflags

    movq 0(%rsi), %rbx
    movq 8(%rsi), %rbp
    movq 16(%rsi), %r12
    movq 24(%rsi), %r13
    movq 32(%rsi), %r14
    movq 40(%rsi), %r15

    popfq               # restores next's IF with the return address on top
    ret
.size context_switch, . - context_switch

.section .note.GNU-stack, "", @progbits
