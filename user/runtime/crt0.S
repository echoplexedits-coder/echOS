/*
 * EchOS — user program entry point.
 *
 * The kernel enters a program with iretq at its ELF entry point and with rsp
 * pointing at the initial stack it built. By construction that stack is
 * 16-byte aligned and begins with argc, followed by argv[0..argc-1], a NULL,
 * the environment pointers, a NULL, and the auxiliary vector:
 *
 *   rsp ->  argc
 *           argv[0] ... argv[argc-1], NULL
 *           envp[0] ... envp[n-1], NULL
 *           { a_type, a_val } ... { AT_NULL, 0 }
 *
 * _start recovers the three arrays, aligns the stack for the call (the ABI
 * requires rsp % 16 == 0 immediately before a call) and calls the C runtime,
 * which never returns.
 */

.section .text
.global _start
.type _start, @function
_start:
    xorl %ebp, %ebp              /* outermost frame */

    movq (%rsp), %rdi            /* argc */
    leaq 8(%rsp), %rsi           /* argv */
    leaq 8(%rsi,%rdi,8), %rdx    /* envp = argv + (argc + 1) pointers */

    andq $-16, %rsp              /* align for the call */
    call echos_start

    /* echos_start() calls exit(); reaching this means it returned. */
1:  hlt
    jmp 1b
.size _start, . - _start

.section .note.GNU-stack, "", @progbits
