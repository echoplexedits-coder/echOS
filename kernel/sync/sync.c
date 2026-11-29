/*
 * EchOS — kernel synchronization primitives.
 *
 * See <echos/sync.h> for the lock-ordering and context-safety rules. This file
 * is the mechanism, built entirely on two things the kernel already has: the
 * interrupt-disable pair (irq_save_disable/irq_restore) for mutual exclusion
 * on a single CPU, and the scheduler's wait channels for blocking without
 * busy-waiting.
 *
 * Every blocking primitive follows the same shape:
 *
 *   loop:
 *     disable interrupts
 *     if the condition is now true: take it, re-enable, return
 *     account for the wait
 *     scheduler_block(channel)   // IRQ-safe, restores the disabled state
 *     account for the wake
 *     re-enable interrupts
 *
 * The condition check and the decision to block happen with interrupts
 * disabled, so no wakeup can slip between them. A woken thread re-checks the
 * condition because a wakeup is a hint, not a guarantee: another waiter may
 * have taken the resource first.
 */

#include <echos/sync.h>
#include <echos/scheduler.h>
#include <echos/atomic.h>
#include <echos/irq.h>
#include <echos/types.h>

/* ------------------------------------------------------------------------- */
/* Spinlock                                                                  */
/* ------------------------------------------------------------------------- */

void spin_init(struct spinlock *lock) {
    if (lock != NULL) {
        lock->lock = 0;
    }
}

uint64_t spin_lock_irqsave(struct spinlock *lock) {
    uint64_t flags = irq_save_disable();
    if (lock == NULL) {
        return flags;
    }
    while (atomic_exchange(&lock->lock, 1) != 0) {
        while (atomic_load(&lock->lock) != 0) {
            __asm__ volatile("pause");
        }
    }
    return flags;
}

void spin_unlock_irqrestore(struct spinlock *lock, uint64_t flags) {
    if (lock != NULL) {
        atomic_store(&lock->lock, 0);
    }
    irq_restore(flags);
}

/* ------------------------------------------------------------------------- */
/* Mutex                                                                     */
/* ------------------------------------------------------------------------- */

void mutex_init(struct mutex *mutex) {
    if (mutex == NULL) {
        return;
    }
    mutex->channel = (uint64_t)(uintptr_t)mutex;
    mutex->owner = NULL;
    mutex->waiters = 0;
}

void mutex_lock(struct mutex *mutex) {
    if (mutex == NULL) {
        return;
    }
    for (;;) {
        uint64_t flags = irq_save_disable();
        if (mutex->owner == NULL) {
            mutex->owner = thread_current();
            irq_restore(flags);
            return;
        }
        mutex->waiters++;
        scheduler_block(mutex->channel);
        mutex->waiters--;
        irq_restore(flags);
    }
}

bool mutex_trylock(struct mutex *mutex) {
    if (mutex == NULL) {
        return false;
    }
    uint64_t flags = irq_save_disable();
    bool taken = false;
    if (mutex->owner == NULL) {
        mutex->owner = thread_current();
        taken = true;
    }
    irq_restore(flags);
    return taken;
}

void mutex_unlock(struct mutex *mutex) {
    if (mutex == NULL) {
        return;
    }
    uint64_t flags = irq_save_disable();
    mutex->owner = NULL;
    if (mutex->waiters != 0) {
        scheduler_wake_one(mutex->channel);
    }
    irq_restore(flags);
}

bool mutex_owned_by_current(const struct mutex *mutex) {
    return mutex != NULL && mutex->owner == thread_current();
}

/* ------------------------------------------------------------------------- */
/* Semaphore                                                                 */
/* ------------------------------------------------------------------------- */

void semaphore_init(struct semaphore *semaphore, uint32_t initial) {
    if (semaphore == NULL) {
        return;
    }
    semaphore->channel = (uint64_t)(uintptr_t)semaphore;
    semaphore->count = initial;
    semaphore->waiters = 0;
}

void semaphore_wait(struct semaphore *semaphore) {
    if (semaphore == NULL) {
        return;
    }
    for (;;) {
        uint64_t flags = irq_save_disable();
        if (semaphore->count != 0) {
            semaphore->count--;
            irq_restore(flags);
            return;
        }
        semaphore->waiters++;
        scheduler_block(semaphore->channel);
        semaphore->waiters--;
        irq_restore(flags);
    }
}

bool semaphore_trywait(struct semaphore *semaphore) {
    if (semaphore == NULL) {
        return false;
    }
    uint64_t flags = irq_save_disable();
    bool taken = false;
    if (semaphore->count != 0) {
        semaphore->count--;
        taken = true;
    }
    irq_restore(flags);
    return taken;
}

void semaphore_post(struct semaphore *semaphore) {
    if (semaphore == NULL) {
        return;
    }
    uint64_t flags = irq_save_disable();
    semaphore->count++;
    if (semaphore->waiters != 0) {
        scheduler_wake_one(semaphore->channel);
    }
    irq_restore(flags);
}

/* ------------------------------------------------------------------------- */
/* Wait queue                                                                */
/* ------------------------------------------------------------------------- */

void wait_queue_init(struct wait_queue *queue) {
    if (queue == NULL) {
        return;
    }
    queue->channel = (uint64_t)(uintptr_t)queue;
    queue->waiters = 0;
}

void wait_queue_block(struct wait_queue *queue) {
    if (queue == NULL) {
        return;
    }
    uint64_t flags = irq_save_disable();
    queue->waiters++;
    scheduler_block(queue->channel);
    queue->waiters--;
    irq_restore(flags);
}

void wait_queue_wake_one(struct wait_queue *queue) {
    if (queue == NULL) {
        return;
    }
    uint64_t flags = irq_save_disable();
    if (queue->waiters != 0) {
        scheduler_wake_one(queue->channel);
    }
    irq_restore(flags);
}

void wait_queue_wake_all(struct wait_queue *queue) {
    if (queue == NULL) {
        return;
    }
    uint64_t flags = irq_save_disable();
    scheduler_wake_all(queue->channel);
    irq_restore(flags);
}

uint32_t wait_queue_count(const struct wait_queue *queue) {
    return (queue != NULL) ? queue->waiters : 0;
}

/* ------------------------------------------------------------------------- */
/* Condition variable                                                        */
/* ------------------------------------------------------------------------- */

void condvar_init(struct condvar *condvar) {
    if (condvar != NULL) {
        wait_queue_init(&condvar->queue);
    }
}

void condvar_wait(struct condvar *condvar, struct mutex *mutex) {
    if (condvar == NULL || mutex == NULL) {
        return;
    }
    /*
     * Interrupts stay disabled from the unlock until the thread is parked, so
     * a signal that arrives in between cannot be lost: it either sees this
     * thread already on the wait channel (and wakes it) or it happens after,
     * when the predicate change is visible to the re-check that follows.
     */
    uint64_t flags = irq_save_disable();
    mutex_unlock(mutex);
    wait_queue_block(&condvar->queue);
    mutex_lock(mutex);
    irq_restore(flags);
}

void condvar_signal(struct condvar *condvar) {
    if (condvar != NULL) {
        wait_queue_wake_one(&condvar->queue);
    }
}

void condvar_broadcast(struct condvar *condvar) {
    if (condvar != NULL) {
        wait_queue_wake_all(&condvar->queue);
    }
}
