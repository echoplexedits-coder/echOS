/* EchOS — kernel synchronization primitives (Milestone 11) */
#ifndef ECHOS_SYNC_H
#define ECHOS_SYNC_H

#include <echos/types.h>
#include <echos/thread.h>

/*
 * Locking rules for this kernel (single CPU, preemptive timer, interrupt
 * handler that can wake threads):
 *
 *  - A spinlock may be held only for a bounded, allocation-free section, and
 *    interrupts must be disabled on the CPU while it is held
 *    (spin_lock_irqsave does both). It must never be held across a blocking
 *    call, a syscall copy to user memory, or anything that can sleep.
 *
 *  - Mutexes, semaphores, condition variables and wait queues block by parking
 *    the calling thread on a scheduler wait channel. They are safe from
 *    thread context only: never from an interrupt handler, and never with
 *    interrupts disabled (the block has to let IRQ0 run).
 *
 *  - Lock order, when more than one is held: spinlock -> mutex. A condition
 *    variable is always used with exactly one mutex, and cond_wait() releases
 *    that mutex while blocked, so no other order is possible.
 *
 *  - These primitives are not recursive. A mutex taken twice by the same
 *    thread deadlocks, and that is a bug in the caller, not something the
 *    primitive can detect without owning per-thread bookkeeping.
 */

/* ------------------------------------------------------------------------- */
/* Spinlock                                                                  */
/* ------------------------------------------------------------------------- */

struct spinlock {
    volatile uint64_t lock; /* 0 free, 1 held */
};

void spin_init(struct spinlock *lock);

/* Acquire, disabling interrupts; returns the previous RFLAGS for the unlock. */
uint64_t spin_lock_irqsave(struct spinlock *lock);
void spin_unlock_irqrestore(struct spinlock *lock, uint64_t flags);

/* ------------------------------------------------------------------------- */
/* Mutex                                                                     */
/* ------------------------------------------------------------------------- */

struct mutex {
    uint64_t channel;        /* scheduler wait channel while contended */
    struct thread *owner;    /* NULL when free                         */
    uint32_t waiters;
    uint32_t pad;
};

void mutex_init(struct mutex *mutex);
void mutex_lock(struct mutex *mutex);
bool mutex_trylock(struct mutex *mutex);
void mutex_unlock(struct mutex *mutex);
bool mutex_owned_by_current(const struct mutex *mutex);

/* ------------------------------------------------------------------------- */
/* Semaphore                                                                 */
/* ------------------------------------------------------------------------- */

struct semaphore {
    uint64_t channel;
    uint32_t count;
    uint32_t waiters;
};

void semaphore_init(struct semaphore *semaphore, uint32_t initial);
void semaphore_wait(struct semaphore *semaphore);
bool semaphore_trywait(struct semaphore *semaphore);
void semaphore_post(struct semaphore *semaphore);

/* ------------------------------------------------------------------------- */
/* Wait queue                                                                */
/* ------------------------------------------------------------------------- */

struct wait_queue {
    uint64_t channel;
    uint32_t waiters;
    uint32_t pad;
};

void wait_queue_init(struct wait_queue *queue);

/* Park until someone wakes the queue. Use wait_queue_block() only after
 * checking the condition under the interrupt-disabled section that precedes
 * the call, so a wakeup cannot be lost between the check and the block. */
void wait_queue_block(struct wait_queue *queue);
void wait_queue_wake_one(struct wait_queue *queue);
void wait_queue_wake_all(struct wait_queue *queue);
uint32_t wait_queue_count(const struct wait_queue *queue);

/* ------------------------------------------------------------------------- */
/* Condition variable                                                        */
/* ------------------------------------------------------------------------- */

struct condvar {
    struct wait_queue queue;
};

void condvar_init(struct condvar *condvar);

/* Atomically release `mutex`, block, then reacquire the mutex. */
void condvar_wait(struct condvar *condvar, struct mutex *mutex);
void condvar_signal(struct condvar *condvar);
void condvar_broadcast(struct condvar *condvar);

#endif /* ECHOS_SYNC_H */
