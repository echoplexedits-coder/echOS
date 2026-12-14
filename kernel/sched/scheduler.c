/*
 * EchOS — scheduler (Milestone 7).
 *
 * Round-robin over a single ready queue, driven two ways:
 *
 *   - cooperatively, when a thread calls schedule() through thread_yield(),
 *     thread_exit() or thread_sleep_ms();
 *   - preemptively, when IRQ0 uses up the current thread's slice.
 *
 * The timer is the only source of asynchrony, so every update of the queue
 * lists runs with interrupts disabled (irq_save_disable). Switching stacks is
 * only ever started from schedule(), never from a signal or an NMI.
 *
 * A thread that exits is not freed at once: the switch away from it happens on
 * its own stack. Dead threads go on a zombie list and are freed by a later
 * schedule() (or by scheduler_reap_all()) from a different stack.
 */

#include <echos/scheduler.h>
#include <echos/thread.h>
#include <echos/process.h>
#include <echos/heap.h>
#include <echos/fpu.h>
#include <echos/irq.h>
#include <echos/pit.h>
#include <echos/types.h>
#include <echos/kprintf.h>
#include <echos/panic.h>
#include <echos/vmm.h>
#include <echos/gdt.h>

static struct thread *ready_head = NULL;
static struct thread *ready_tail = NULL;
static struct thread *sleep_list = NULL;
static struct thread *zombies = NULL;

/*
 * Threads waiting for a condition rather than a deadline. A single list is
 * enough for a handful of processes, and it means a wakeup only has to scan
 * threads that are actually blocked -- it can never move a running or ready
 * thread onto the ready queue twice.
 */
static struct thread *wait_list = NULL;
static uint64_t wait_count = 0;

/* Remove `thread` from the wait list, if it is still on it. */
static void wait_unlink(struct thread *thread) {
    struct thread **link = &wait_list;
    while (*link != NULL) {
        if (*link == thread) {
            *link = thread->wait_next;
            thread->wait_next = NULL;
            thread->wait_channel = 0;
            if (wait_count != 0) {
                wait_count--;
            }
            return;
        }
        link = &(*link)->wait_next;
    }
}

/* Remove `thread` from the sleep list, if it is still on it. */
static void sleep_unlink(struct thread *thread) {
    struct thread **link = &sleep_list;
    while (*link != NULL) {
        if (*link == thread) {
            *link = thread->sleep_next;
            thread->sleep_next = NULL;
            return;
        }
        link = &(*link)->sleep_next;
    }
}

static bool resched_pending = false;
static uint32_t slice_counter = 0;
static uint64_t reaped_total = 0;
static uint64_t ready_size = 0;
static bool preempting = false;
static struct scheduler_stats stats;

static void ready_remove(struct thread *thread);

/* Append to the ready queue. Caller holds the interrupt lock. */
static void ready_append(struct thread *thread) {
    /*
     * A thread may be on the ready queue at most once. A duplicate entry is
     * not merely untidy: thread->next is the queue link, so appending a thread
     * that is already queued overwrites its link and orphans every node behind
     * it -- those threads keep state THREAD_READY and simply never run again.
     * That is a permanent deadlock for a process waiting on one of them.
     */
    ready_remove(thread);
    thread->next = NULL;
    thread->state = THREAD_READY;
    if (ready_tail != NULL) {
        ready_tail->next = thread;
    } else {
        ready_head = thread;
    }
    ready_tail = thread;
    ready_size++;
    if (ready_size > stats.max_ready) {
        stats.max_ready = ready_size;
    }

    /*
     * A thread that enters a higher scheduling class than the running thread
     * asks for the CPU at the next scheduling point instead of waiting for the
     * current slice to expire. Same-class arrivals keep plain round-robin.
     */
    if (current_thread != NULL && current_thread != thread &&
        current_thread->state == THREAD_RUNNING &&
        thread->priority > current_thread->priority) {
        resched_pending = true;
    }
}

/*
 * Put a thread at the head of the ready queue. Used for threads woken from
 * sleep: they have already waited for their deadline, so queueing them behind
 * a full round of running threads would add a whole round of latency to every
 * sleep.
 */
static void ready_push_front(struct thread *thread) {
    thread->next = ready_head;
    thread->state = THREAD_READY;
    ready_head = thread;
    if (ready_tail == NULL) {
        ready_tail = thread;
    }
    ready_size++;
    if (ready_size > stats.max_ready) {
        stats.max_ready = ready_size;
    }
}

/* Unlink a thread from the middle of the ready queue. Caller holds the lock. */
static void ready_remove(struct thread *thread) {
    struct thread **link = &ready_head;
    while (*link != NULL) {
        if (*link == thread) {
            *link = thread->next;
            thread->next = NULL;
            if (ready_tail == thread) {
                ready_tail = NULL;
                for (struct thread *node = ready_head; node != NULL;
                     node = node->next) {
                    ready_tail = node;
                }
            }
            if (ready_size != 0) {
                ready_size--;
            }
            if (thread->state == THREAD_READY) {
                thread->state = THREAD_RUNNING;
            }
            return;
        }
        link = &(*link)->next;
    }
}

static uint64_t ready_count(void) {
    return ready_size;
}

/*
 * Highest priority first, then oldest arrival. A linear scan is the honest
 * data structure here: the queue holds at most PROCESS_MAX runnable threads and
 * the scan costs less than maintaining 32 separate lists would, while making
 * the policy obvious from the code. Ties keep round-robin order because the
 * scan stops at the first thread of the best class.
 */
static struct thread *pick_next(void) {
    struct thread *best = NULL;
    for (struct thread *node = ready_head; node != NULL; node = node->next) {
        if (best == NULL || node->priority > best->priority) {
            best = node;
        }
    }
    return best;
}

/* Remove and return `thread` from the ready list. Caller holds the lock. */
static void ready_take(struct thread *thread) {
    struct thread **link = &ready_head;
    struct thread *previous = NULL;
    while (*link != NULL) {
        if (*link == thread) {
            *link = thread->next;
            if (ready_tail == thread) {
                ready_tail = previous;
            }
            thread->next = NULL;
            if (ready_size != 0) {
                ready_size--;
            }
            return;
        }
        previous = *link;
        link = &(*link)->next;
    }
}

/*
 * Free the stacks of finished threads. `live_stack` is the stack we are
 * currently executing on (the thread that just died); it must survive this
 * call because its frames are still in use until the switch completes.
 */
static void reap_zombies(uint64_t live_stack) {
    struct thread **link = &zombies;
    while (*link != NULL) {
        struct thread *zombie = *link;
        if (zombie->stack_base != NULL &&
            (uint64_t)(uintptr_t)zombie->stack_base == live_stack) {
            link = &zombie->next;
            continue;
        }
        *link = zombie->next;
        zombie->next = NULL;

        uint64_t space = zombie->space;
        void (*on_reap)(void *) = zombie->on_reap;
        void *owner = zombie->owner;

        kfree(zombie->stack_base);
        kfree(zombie);
        reaped_total++;
        stats.reaped++;

        /*
         * The address space is deliberately *not* destroyed here. It belongs to
         * the owner (a process), which is the only thing that knows the right
         * order -- descriptors first, then the tables -- and destroying it in
         * both places would free it twice. The hook is the single cleanup
         * point, and it runs after this thread's stack and control block are
         * gone, so the CPU is no longer executing on either.
         *
         * A thread that carries a space but no hook would leak that space
         * silently, so it is treated as a kernel bug rather than ignored.
         */
        if (space != 0 && on_reap == NULL) {
            panic("scheduler: a thread with an address space has no reap hook");
        }
        if (on_reap != NULL) {
            on_reap(owner);
        }
    }
}

void scheduler_init(void) {
    struct thread *idle = kcalloc(1, sizeof(struct thread));
    if (idle == NULL) {
        return;
    }

    idle->id = 0;
    idle->state = THREAD_RUNNING;
    idle->name = "idle";
    idle->stack_base = NULL;
    idle->stack_size = 0;
    idle->priority = THREAD_PRIORITY_MIN;

    current_thread = idle;
    ready_head = NULL;
    ready_tail = NULL;
    sleep_list = NULL;
    zombies = NULL;
    resched_pending = false;
    slice_counter = 0;
    ready_size = 0;
    preempting = false;
    stats = (struct scheduler_stats){0};
}

void scheduler_tick(void) {
    uint64_t now = timer_ticks();

    if (current_thread != NULL) {
        current_thread->run_ticks++;
    }
    if (ready_size == 0) {
        stats.idle_ticks++;
    }

    /* Return every sleeper whose deadline has passed to the ready queue. */
    struct thread **link = &sleep_list;
    while (*link != NULL) {
        struct thread *sleeper = *link;
        if (now >= sleeper->wake_tick) {
            *link = sleeper->sleep_next;
            sleeper->sleep_next = NULL;
            /*
             * A timed wait sits on the sleep list and the wait list at once.
             * The deadline owns it from here, so drop the wait entry: leaving
             * it would let a later wake_all enqueue a thread that is already
             * ready or running.
             */
            wait_unlink(sleeper);
            /*
             * A sleeper that is still the running thread (it idled until the
             * timer fired) is not on any queue: mark it ready and let
             * scheduler_block_current() notice on its next iteration.
             */
            if (sleeper == current_thread) {
                sleeper->state = THREAD_READY;
            } else {
                ready_push_front(sleeper);
                /* Do not make a woken thread wait for the rest of the
                 * current slice: switch at the end of this tick. */
                resched_pending = true;
            }
        } else {
            link = &sleeper->sleep_next;
        }
    }

    if (++slice_counter >= SCHED_SLICE_TICKS) {
        slice_counter = 0;
        resched_pending = true;
    }
}

bool scheduler_needs_resched(void) {
    return resched_pending;
}

uint64_t scheduler_ready_count(void) {
    uint64_t flags = irq_save_disable();
    uint64_t count = ready_count();
    irq_restore(flags);
    return count;
}

void scheduler_enqueue(struct thread *thread) {
    if (thread == NULL) {
        return;
    }
    uint64_t flags = irq_save_disable();
    ready_append(thread);
    irq_restore(flags);
}

void schedule(void) {
    struct thread *prev = current_thread;
    if (prev == NULL) {
        return;
    }

    uint64_t flags = irq_save_disable();

    /*
     * Reap before deciding whether there is anything to run. A finished
     * thread's reap hook is what wakes whoever is waiting for it (a parent in
     * waitpid, a pipe reader, a console reader); if that wake is skipped here
     * because the ready queue currently looks empty, the only thread that
     * could have run it is already dead and the system deadlocks. The stack we
     * are executing on is excluded, so this never frees the current stack.
     */
    reap_zombies((uint64_t)(uintptr_t)prev->stack_base);

    if (ready_head == NULL) {
        /* Nothing else to run: keep going. Cooperative callers rely on this
         * (a yield with no competitor must not do anything). A wake from the
         * reap above puts the woken thread at the back of the queue, so this
         * check happens after it, not before. */
        resched_pending = false;
        irq_restore(flags);
        return;
    }

    struct thread *next = pick_next();
    if (next == NULL) {
        ready_head = NULL;
        ready_tail = NULL;
        ready_size = 0;
        resched_pending = false;
        irq_restore(flags);
        return;
    }
    next->state = THREAD_RUNNING;
    next->switches_in++;
    stats.switches++;
    if (preempting) {
        stats.preemptions++;
        preempting = false;
    }

    ready_take(next);
    if (prev->state == THREAD_DEAD) {
        prev->next = zombies;
        zombies = prev;
    } else if (prev == next) {
        /*
         * The pick came back with the thread that is already running: it was
         * taken off the queue above and keeps the CPU, so putting it back
         * would leave a running thread queued as well.
         */
    } else if (prev->state != THREAD_BLOCKED) {
        /* RUNNING or READY: either way it belongs back on the queue. */
        ready_append(prev);
    }
    /* A BLOCKED thread stays off every queue; IRQ0 will bring it back. */

    /*
     * Keep the process bookkeeping in step with the scheduler. A process whose
     * thread was preempted is not running any more, so it is READY; the thread
     * that is about to run belongs to a RUNNING process. A thread that blocked
     * on purpose (wait, sleep, pipe, console) already marked its process
     * BLOCKED and keeps that state until it is woken, and a dead thread's
     * process keeps its state until process_release() decides between ZOMBIE
     * and REAPED -- so neither is touched here.
     */
    if (prev != next) {
        if (prev->owner != NULL && prev->state == THREAD_READY) {
            process_mark_ready((struct process *)prev->owner);
        }
        if (next->owner != NULL) {
            process_mark_running((struct process *)next->owner);
        }
    }

    current_thread = next;
    resched_pending = false;
    slice_counter = 0;

    /* The early reap above already freed everything but the current stack;
     * a thread that just died is still excluded here, and will be freed by the
     * next schedule() from another stack. */

    /*
     * Run the next thread on its own address space and its own kernel stack.
     * RSP0 matters as soon as a thread can enter ring 3: the CPU switches to
     * it on every ring 3 -> ring 0 transition, including syscalls and timer
     * interrupts, so it must name the stack belonging to the thread that is
     * about to run.
     *
     * CR3 itself is the record of which space is loaded -- comparing against
     * it means the scheduler cannot hold a stale idea of the current space and
     * skip a reload that was needed.
     */
    if (next->space != vmm_current_space()) {
        vmm_switch_space(next->space);
    }
    if (next->stack_base != NULL) {
        tss_set_kernel_stack((uint64_t)(uintptr_t)(next->stack_base +
                                                   next->stack_size));
    } else {
        tss_reset_kernel_stack();
    }

    if (prev != next) {
        /*
         * The FPU state travels with the thread. Save the outgoing thread's
         * 512-byte image, load the incoming one (or reset to defaults for a
         * thread that has never run), and when this thread is scheduled again
         * -- which is where this call returns -- put its own state back, since
         * whoever ran in between left its own in the registers.
         */
        fpu_save(prev);
        fpu_restore(next);
        if (prev->fs_base != next->fs_base) gdt_set_fs_base(next->fs_base);
        context_switch(prev, next);
        fpu_restore(prev);
    }

    irq_restore(flags);
}

void scheduler_preempt(void) {
    if (current_thread == NULL || !resched_pending) {
        return;
    }
    /*
     * Only a running thread may be preempted. A thread that is already ready
     * (woken by this very tick while it idled) or blocked is not on the ready
     * queue, so switching away from it here would lose it.
     */
    if (current_thread->state != THREAD_RUNNING || ready_head == NULL) {
        resched_pending = false;
        return;
    }
    preempting = true;
    schedule();
    preempting = false;
}

void scheduler_note_yield(void) {
    uint64_t flags = irq_save_disable();
    stats.yields++;
    irq_restore(flags);
}

void scheduler_set_priority(struct thread *thread, int priority) {
    if (thread == NULL) {
        return;
    }
    if (priority < THREAD_PRIORITY_MIN) {
        priority = THREAD_PRIORITY_MIN;
    }
    if (priority > THREAD_PRIORITY_MAX) {
        priority = THREAD_PRIORITY_MAX;
    }

    uint64_t flags = irq_save_disable();
    thread->priority = priority;
    /* Lowering the running thread's class is what lets a waiting peer in; the
     * next tick notices it. Raising one that is already runnable does the
     * same for the opposite reason. */
    if (current_thread != NULL && thread != current_thread &&
        thread->state == THREAD_READY &&
        thread->priority > current_thread->priority) {
        resched_pending = true;
    }
    irq_restore(flags);
}

int scheduler_priority(const struct thread *thread) {
    return (thread != NULL) ? thread->priority : THREAD_PRIORITY_DEFAULT;
}

void scheduler_get_stats(struct scheduler_stats *out) {
    if (out == NULL) {
        return;
    }
    uint64_t flags = irq_save_disable();
    *out = stats;
    out->reaped = reaped_total;
    irq_restore(flags);
}

void scheduler_block_current(uint64_t wake_tick) {
    struct thread *self = current_thread;
    if (self == NULL) {
        return;
    }

    uint64_t flags = irq_save_disable();

    self->state = THREAD_BLOCKED;
    self->wake_tick = wake_tick;
    self->sleep_next = sleep_list;
    sleep_list = self;
    stats.sleeps++;

    /*
     * Sleep until the timer wakes us. With other threads runnable we switch
     * away; with nothing runnable we idle, because the tick that wakes us is
     * the only thing that can make progress here.
     */
    for (;;) {
        if (self->state != THREAD_BLOCKED) {
            break;
        }
        if (ready_head != NULL) {
            schedule();
        } else {
            __asm__ volatile("sti; hlt" : : : "memory");
        }
    }

    self->state = THREAD_RUNNING;
    irq_restore(flags);
}

/*
 * Park the current thread on `channel` until someone wakes it. The caller has
 * already decided, under the same interrupt-disabled section that calls this,
 * that the condition is not met -- so there is no window in which a wakeup
 * could be lost between the check and the block.
 */
void scheduler_block(uint64_t channel) {
    struct thread *self = current_thread;
    if (self == NULL) {
        return;
    }
    if (channel == 0) {
        panic("scheduler: a wait channel may not be 0");
    }

    uint64_t flags = irq_save_disable();

    self->state = THREAD_BLOCKED;
    self->wait_channel = channel;
    self->wait_next = wait_list;
    wait_list = self;
    wait_count++;
    stats.blocks++;

    for (;;) {
        if (self->state != THREAD_BLOCKED) {
            break;
        }
        if (ready_head != NULL) {
            schedule();
        } else {
            /* Nothing runnable: sleep until the next interrupt, which may be
             * the one that wakes us (console input or a child's exit). */
            __asm__ volatile("sti; hlt" : : : "memory");
            __asm__ volatile("cli" : : : "memory");
        }
    }

    if (self->wait_channel != 0) {
        /* The waker does not always get to remove us (a thread woken while it
         * idles stays on the list until now); make the state consistent. */
        struct thread **link = &wait_list;
        while (*link != NULL) {
            if (*link == self) {
                *link = self->wait_next;
                if (wait_count != 0) {
                    wait_count--;
                }
                break;
            }
            link = &(*link)->wait_next;
        }
        self->wait_next = NULL;
        self->wait_channel = 0;
    }

    /*
     * If we were woken while idling inside this very function, the waker put
     * us on the ready queue -- but we are the current thread and are about to
     * keep running, so that queue entry would schedule us a second time.
     */
    if (self->state == THREAD_READY) {
        ready_remove(self);
    }

    self->state = THREAD_RUNNING;
    irq_restore(flags);
}

/*
 * Park the current thread on `channel` until someone wakes it, or until
 * `wake_tick` passes. The thread is on both lists, so either a waker or the
 * timer can make it ready; scheduler_tick() drops the wait entry when it wakes
 * a sleeper, and this function drops whichever entry is left. A condition wait
 * that forgets a deadline is used where a wakeup is certain (a pipe peer); a
 * timed wait is used where a missed wakeup must degrade to one late timeout
 * instead of a thread that never runs again.
 */
void scheduler_block_timeout(uint64_t channel, uint64_t wake_tick) {
    struct thread *self = current_thread;
    if (self == NULL) {
        return;
    }
    if (channel == 0) {
        panic("scheduler: a wait channel may not be 0");
    }

    uint64_t flags = irq_save_disable();

    self->state = THREAD_BLOCKED;
    self->wait_channel = channel;
    self->wait_next = wait_list;
    wait_list = self;
    wait_count++;
    self->wake_tick = wake_tick;
    self->sleep_next = sleep_list;
    sleep_list = self;
    stats.blocks++;

    for (;;) {
        if (self->state != THREAD_BLOCKED) {
            break;
        }
        if (ready_head != NULL) {
            schedule();
        } else {
            __asm__ volatile("sti; hlt" : : : "memory");
            __asm__ volatile("cli" : : : "memory");
        }
    }

    wait_unlink(self);
    sleep_unlink(self);

    if (self->state == THREAD_READY) {
        ready_remove(self);
    }

    self->state = THREAD_RUNNING;
    irq_restore(flags);
}

uint64_t scheduler_wake_all(uint64_t channel) {
    if (channel == 0) {
        return 0;
    }

    uint64_t flags = irq_save_disable();
    uint64_t woken = 0;
    struct thread **link = &wait_list;
    while (*link != NULL) {
        struct thread *thread = *link;
        if (thread->wait_channel != channel) {
            link = &thread->wait_next;
            continue;
        }
        *link = thread->wait_next;
        thread->wait_next = NULL;
        thread->wait_channel = 0;
        if (wait_count != 0) {
            wait_count--;
        }
        /* A timed waiter (scheduler_block_timeout) is on the sleep list as
         * well as the wait list. Drop it there too: otherwise the timer tick
         * would re-process it and enqueue it a second time. */
        sleep_unlink(thread);
        thread->wake_tick = 0;
        if (thread->state == THREAD_BLOCKED) {
            /* A thread waiting on this channel cannot be on the ready queue or
             * sleeping: blocked threads are on exactly one of the two lists. */
            ready_append(thread);
            resched_pending = true;
            woken++;
        }
    }
    stats.wakeups += woken;
    irq_restore(flags);
    return woken;
}

uint64_t scheduler_wake_one(uint64_t channel) {
    if (channel == 0) {
        return 0;
    }

    uint64_t flags = irq_save_disable();
    uint64_t woken = 0;
    struct thread **link = &wait_list;
    while (*link != NULL) {
        struct thread *thread = *link;
        if (thread->wait_channel != channel) {
            link = &thread->wait_next;
            continue;
        }
        *link = thread->wait_next;
        thread->wait_next = NULL;
        thread->wait_channel = 0;
        if (wait_count != 0) {
            wait_count--;
        }
        sleep_unlink(thread);
        thread->wake_tick = 0;
        if (thread->state == THREAD_BLOCKED) {
            ready_append(thread);
            resched_pending = true;
            woken = 1;
        }
        break;
    }
    stats.wakeups += woken;
    irq_restore(flags);
    return woken;
}

/*
 * Wake a thread that is blocked on purpose, as if its wait had ended. Used by
 * signal generation: a process parked in read()/wait()/sleep() has to return
 * to a boundary before it can take a signal, and only waking it gets it there.
 *
 * A thread that is not blocked is left alone -- a running or ready thread will
 * reach a boundary by itself, and touching it here would corrupt the queue.
 */
bool scheduler_interrupt_thread(struct thread *thread) {
    if (thread == NULL) {
        return false;
    }

    uint64_t flags = irq_save_disable();
    bool woken = false;

    if (thread->state == THREAD_BLOCKED) {
        struct thread **link = &wait_list;
        while (*link != NULL) {
            if (*link == thread) {
                *link = thread->wait_next;
                thread->wait_next = NULL;
                thread->wait_channel = 0;
                if (wait_count != 0) {
                    wait_count--;
                }
                break;
            }
            link = &(*link)->wait_next;
        }
        struct thread **sleeper = &sleep_list;
        while (*sleeper != NULL) {
            if (*sleeper == thread) {
                *sleeper = thread->sleep_next;
                thread->sleep_next = NULL;
                break;
            }
            sleeper = &(*sleeper)->sleep_next;
        }
        ready_append(thread);
        resched_pending = true;
        woken = true;
    }

    irq_restore(flags);
    return woken;
}

uint64_t scheduler_blocked_count(void) {
    uint64_t flags = irq_save_disable();
    uint64_t count = wait_count;
    irq_restore(flags);
    return count;
}

uint64_t scheduler_reap_all(void) {
    uint64_t flags = irq_save_disable();
    reap_zombies(0); /* called from the idle thread: nothing to exclude */
    irq_restore(flags);
    return reaped_total;
}
