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
int hardware_random(uint64_t *words, unsigned count);

/* Called by the interrupt dispatcher for vector 0x80. */
struct process;
void syscall_stream_release(struct process *p);
void syscall_dispatch(struct interrupt_frame *frame);

struct process;

/*
 * Validated copies into and out of a user address space. Both resolve a
 * copy-on-write or lazy page on the calling process's behalf first (the way a
 * user-mode store would), then copy through whatever CR3 holds. A short or
 * unmapped range is refused, never partly written by the kernel's choice.
 *
 * They are public because signal delivery builds its frame with them: the
 * handler stack is ordinary user memory and must obey the same rules as any
 * other kernel write into a process.
 */
bool echos_copy_to_user(uint64_t space, uint64_t address, const void *data,
                        uint64_t length);
bool echos_copy_from_user(uint64_t space, uint64_t address, void *data,
                          uint64_t length);

/*
 * SYS_SIGRETURN: restore the user context in `frame` from the signal frame at
 * frame->rdi. Defined in kernel/proc/signal.c.
 */
int64_t signal_return(struct process *process, struct interrupt_frame *frame);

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
