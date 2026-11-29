/* EchOS — system call interface */
#ifndef ECHOS_SYSCALL_H
#define ECHOS_SYSCALL_H

#include <echos/types.h>
#include <echos/idt.h>
#include <echos/abi.h> /* the authoritative numbers, shared with user space */

/*
 * Syscalls enter through `int 0x80`, the only IDT gate with DPL 3. The
 * processor switches to TSS.RSP0 on the way in, so the kernel runs on the
 * calling thread's own stack; the stub builds the same frame shape as every
 * other vector, which is why syscalls need no separate save/restore path.
 *
 * Convention (defined once, in <echos/abi.h>): number in RAX, arguments in
 * RDI, RSI, RDX; the result is written back to RAX in the frame and returned
 * to ring 3 by iretq. A result in [-1, -4095] is -errno; anything else is a
 * normal return value.
 *
 * `int 0x80` is an interrupt gate, so IF is clear for the whole syscall: a
 * syscall cannot be preempted or blocked, and it runs on the caller's CR3.
 * That is exactly what makes copy-in/copy-out safe: the page tables cannot
 * change underneath the validation.
 */

/* The gate vector, spelled the way the IDT installation code reads it. */
#define SYS_SYSCALL_VECTOR SYS_VECTOR

/* Install the ring-3 gate. Called from idt_init(). */
void syscall_init(void);

/* Called by the interrupt dispatcher for vector 0x80. */
void syscall_dispatch(struct interrupt_frame *frame);

/* Counters reported by the boot test. */
uint64_t syscall_count(void);
uint64_t syscall_write_count(void);
uint64_t syscall_read_count(void);
uint64_t syscall_open_count(void);
uint64_t syscall_close_count(void);
uint64_t syscall_exit_count(void);
uint64_t syscall_getpid_count(void);
uint64_t syscall_getticks_count(void);
uint64_t syscall_reject_count(void);

#endif /* ECHOS_SYSCALL_H */
