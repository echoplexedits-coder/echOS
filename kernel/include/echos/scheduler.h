/* EchOS — scheduler (Milestone 7) */
#ifndef ECHOS_SCHEDULER_H
#define ECHOS_SCHEDULER_H

#include <echos/types.h>
#include <echos/thread.h>

/* Timer ticks a thread may run before the timer preempts it. */
#define SCHED_SLICE_TICKS 10

/* Initialise the scheduler; the calling context becomes the boot/idle thread. */
void scheduler_init(void);

/*
 * Timer tick hook, called from IRQ0. Wakes expired sleepers and asks for a
 * reschedule once the current slice is used up.
 */
void scheduler_tick(void);

/*
 * Preempt the current thread if the timer asked for it and something else is
 * ready. Called from the IRQ0 handler after the EOI.
 */
void scheduler_preempt(void);

/* Enqueue a newly created (or woken) thread on the ready queue. */
void scheduler_enqueue(struct thread *thread);

/* Pick the next ready thread and switch to it. */
void schedule(void);

/*
 * Block the current thread until `wake_tick`, then return. The thread is not
 * on the ready queue while it sleeps; IRQ0 puts it back when the tick is due.
 */
void scheduler_block_current(uint64_t wake_tick);

/*
 * Block the current thread until another thread wakes it on `channel`.
 * `channel` must be a live kernel object's address (never 0). The caller is
 * expected to have checked the condition it is waiting for in the same
 * interrupt-disabled region; scheduler_block() re-enables interrupts only when
 * it has to idle.
 */
void scheduler_block(uint64_t channel);

/* Move every thread blocked on `channel` back to the ready queue. */
uint64_t scheduler_wake_all(uint64_t channel);

/* Threads blocked on a wait channel right now. */
uint64_t scheduler_blocked_count(void);

/* Free the stacks of finished threads. Returns the total reaped so far. */
uint64_t scheduler_reap_all(void);

/* Number of threads currently on the ready queue. */
uint64_t scheduler_ready_count(void);

/* True once a reschedule has been requested by the timer. */
bool scheduler_needs_resched(void);

#endif /* ECHOS_SCHEDULER_H */
