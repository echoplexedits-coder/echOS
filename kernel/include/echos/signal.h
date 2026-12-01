/*
 * EchOS — the signal subsystem (Milestone 18).
 *
 * A signal is a kernel-managed event with three pieces of per-process state:
 *
 *   pending    generated, not yet delivered (one bit per signal)
 *   blocked    the signal mask: a pending signal in this set waits
 *   disposition  default, ignore, or a validated ring-3 handler address
 *
 * Everything below the "generated" line is a kernel decision. User code can
 * only ask the kernel to generate a signal (SYS_KILL, a terminal character, an
 * uncatchable kill) and describe what should happen to it (SYS_SIGACTION,
 * SYS_SIGPROCMASK); it can never write a pending set, a disposition or a saved
 * context directly.
 *
 * Delivery is *not* done from the interrupt handler that generated the signal.
 * A signal is recorded under an interrupt-disabled lock and delivered at the
 * next safe boundary -- the end of a syscall, or the return from an interrupt
 * that interrupted ring 3 -- by signal_deliver_pending(). That boundary is the
 * only place the kernel rewrites the user context to enter a handler, so no
 * signal can run inside an interrupt or corrupt scheduler state.
 *
 * Signals supported: the ECHOS_NSIG range described in <echos/abi.h>. The
 * default action of each is in signal_default_stops() / signal_default_ignores()
 * and described in documentation/SIGNALS.md.
 */
#ifndef ECHOS_SIGNAL_H
#define ECHOS_SIGNAL_H

#include <echos/types.h>
#include <echos/idt.h>
#include <echos/abi.h>

struct process;

/*
 * Generate `signum` for `pid`, with the documented EchOS permission model:
 * a process may signal itself, a direct child, or any process in its own
 * session. pid == 0 names the caller's process group, pid == -1 every process
 * in the caller's session, pid < -1 the group -pid. Returns 0 or -errno.
 * `signum` 0 is an existence/permission check only.
 */
int64_t signal_send(struct process *sender, int64_t pid, int64_t signum);

/* Generate `signum` for one already-identified process (permission checked). */
int64_t signal_send_process(struct process *sender, struct process *target,
                            int64_t signum);

/* Generate `signum` for every member of `pgid`; returns how many accepted. */
uint32_t signal_send_group(struct process *sender, uint32_t pgid,
                           int64_t signum);

/*
 * Deliver every deliverable pending signal at a return-to-user boundary.
 * Called with the user context frame about to be iretq'd. May stop or
 * terminate the process; in the termination case it does not return.
 */
void signal_deliver_pending(struct interrupt_frame *frame);

/* True when a pending signal is deliverable (not blocked, not ignored). */
bool signal_deliverable(const struct process *process);

/* True when the disposition is neither ignore nor default-ignore. */
bool signal_interrupts_syscall(const struct process *process);

/* Default actions, exposed so the delivery path and tests agree. */
bool signal_default_stops(int signum);
bool signal_default_ignores(int signum);

/* Human-readable name for the log and for ps-style output. */
const char *signal_name(int signum);

/* True when `signum` is in the supported range. */
bool signal_valid(int64_t signum);

/* Validate a handler/restorer address for `process` (see signal.c). */
bool signal_handler_address_ok(const struct process *process, uint64_t address);

/* Counters. */
uint64_t signal_total_generated(void);
uint64_t signal_total_delivered(void);
uint64_t signal_total_default_terminations(void);
uint64_t signal_total_stops(void);

#endif /* ECHOS_SIGNAL_H */
