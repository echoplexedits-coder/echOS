/* EchOS — scheduler (Milestone 7) */
#ifndef ECHOS_SCHEDULER_H
#define ECHOS_SCHEDULER_H

#include <echos/types.h>
#include <echos/thread.h>

/* Timer ticks a thread may run before the timer preempts it. */
#define SCHED_SLICE_TICKS 10

/*
 * Scheduler accounting (Milestone 11). Every field is a real counter
 * incremented on the path it names -- none is derived or estimated, so a boot
 * test can assert exact relationships (switches == non-idle context switches,
 * run_ticks sums to ticks actually dispatched, and so on).
 */
struct scheduler_stats {
    uint64_t switches;       /* context switches between two threads       */
    uint64_t preemptions;    /* switches forced by the timer               */
    uint64_t yields;         /* voluntary switches requested by a thread   */
    uint64_t blocks;         /* threads that parked on a wait channel      */
    uint64_t wakeups;        /* threads moved from wait to ready           */
    uint64_t sleeps;         /* threads that blocked on a deadline         */
    uint64_t idle_ticks;     /* ticks with no runnable thread              */
    uint64_t max_ready;      /* most threads ever ready at once            */
    uint64_t reaped;         /* dead threads whose stacks were freed       */
};

/* Snapshot the counters. */
void scheduler_get_stats(struct scheduler_stats *out);

/* Record one voluntary yield (called by thread_yield). */
void scheduler_note_yield(void);

/*
 * Change a thread's priority (clamped to the valid range). A thread that is
 * not the current one simply runs at the new class next time it is picked; a
 * higher-priority thread becoming ready asks for a reschedule so it does not
 * wait for the current thread's slice to run out.
 */
void scheduler_set_priority(struct thread *thread, int priority);

/* The priority the thread is running at (default when unknown). */
int scheduler_priority(const struct thread *thread);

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

/*
 * Block the current thread until another thread wakes it on `channel` or the
 * timer reaches `wake_tick`, whichever comes first. The caller has already
 * checked the condition it is waiting for in the same interrupt-disabled
 * region. A deadline the timer reaches first is not distinguishable from a
 * wakeup to this function: the caller re-checks its condition either way.
 */
void scheduler_block_timeout(uint64_t channel, uint64_t wake_tick);

/* Move every thread blocked on `channel` back to the ready queue. */
uint64_t scheduler_wake_all(uint64_t channel);

/* Move one thread blocked on `channel` back to the ready queue (the oldest
 * waiter). Returns 1 when a thread was woken, 0 when nobody was waiting. */
uint64_t scheduler_wake_one(uint64_t channel);

/* Threads blocked on a wait channel right now. */
uint64_t scheduler_blocked_count(void);

/*
 * Move a blocked thread back onto the ready queue without satisfying the
 * condition it was waiting for. Signal generation uses it so a process blocked
 * in read()/wait()/sleep() reaches the syscall boundary the signal is taken at.
 * Returns true when the thread was blocked and is now ready.
 */
bool scheduler_interrupt_thread(struct thread *thread);

/* Free the stacks of finished threads. Returns the total reaped so far. */
uint64_t scheduler_reap_all(void);

/* Number of threads currently on the ready queue. */
uint64_t scheduler_ready_count(void);

/* True once a reschedule has been requested by the timer. */
bool scheduler_needs_resched(void);

#endif /* ECHOS_SCHEDULER_H */
