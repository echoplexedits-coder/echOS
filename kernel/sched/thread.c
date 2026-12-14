/* EchOS — kernel threads (Milestone 7) */

#include <echos/thread.h>
#include <echos/process.h>
#include <echos/irq.h>
#include <echos/scheduler.h>
#include <echos/heap.h>
#include <echos/pit.h>
#include <echos/types.h>
#include <echos/kprintf.h>

struct thread *current_thread = NULL;

static uint32_t next_thread_id = 1;
static uint64_t thread_created = 0;
static uint64_t thread_finished = 0;

struct thread *thread_current(void) {
    return current_thread;
}

/*
 * First code a new thread runs. Entered by context_switch()'s `ret` with the
 * stack exactly as a call would have left it (rsp % 16 == 8), and with the
 * thread's saved RFLAGS restored, so interrupts are enabled here.
 */
static void thread_trampoline(void) {
    struct thread *self = thread_current();
    if (self != NULL && self->entry != NULL) {
        self->entry(self->arg);
    }
    thread_exit();
}

struct thread *thread_create_pending(const char *name, void (*entry)(void *arg),
                                     void *arg) {
    struct thread *thread = kcalloc(1, sizeof(struct thread));
    if (thread == NULL) {
        return NULL;
    }

    thread->id = next_thread_id++;
    thread->state = THREAD_READY;
    thread->name = name;
    thread->entry = entry;
    thread->arg = arg;
    thread->stack_base = kmalloc(THREAD_STACK_SIZE);
    if (thread->stack_base == NULL) {
        kfree(thread);
        return NULL;
    }
    thread->stack_size = THREAD_STACK_SIZE;
    thread->priority = THREAD_PRIORITY_DEFAULT;
    thread->fpu_valid = false;
    thread->fs_base = 0;

    /*
     * The stack grows downward. context_switch() pushes the restore values
     * (rip, rflags) before jumping, so a 16-byte aligned top still leaves
     * rsp % 16 == 8 on entry to thread_trampoline, as the ABI requires.
     */
    uint64_t top = ((uint64_t)(uintptr_t)thread->stack_base +
                    THREAD_STACK_SIZE) & ~0xFULL;
    thread->context.rsp = top;
    thread->context.rip = (uint64_t)(uintptr_t)thread_trampoline;
    thread->context.rflags = THREAD_INITIAL_RFLAGS;
    thread->context.rbx = 0;
    thread->context.rbp = 0;
    thread->context.r12 = 0;
    thread->context.r13 = 0;
    thread->context.r14 = 0;
    thread->context.r15 = 0;

    return thread;
}

void thread_start(struct thread *thread) {
    if (thread == NULL) {
        return;
    }
    scheduler_enqueue(thread);
    thread_created++;
}

struct thread *thread_create(const char *name, void (*entry)(void *arg),
                             void *arg) {
    struct thread *thread = thread_create_pending(name, entry, arg);
    thread_start(thread);
    return thread;
}

void thread_exit(void) {
    irq_save_disable();
    struct thread *self = thread_current();
    if (self != NULL) {
        if (self->owner && self->space) process_thread_leaving(self->owner, self);
        self->state = THREAD_DEAD;
        thread_finished++;
    }

    /*
     * A dead thread is never put back on the ready queue, so schedule() only
     * returns here when nothing else is runnable. The scheduler frees this
     * thread's stack after switching away from it; the loop below is only a
     * safety net and must not be reached in normal operation.
     */
    for (;;) {
        schedule();
        __asm__ volatile("sti; hlt" : : : "memory");
    }
}

void thread_yield(void) {
    scheduler_note_yield();
    schedule();
}

void thread_sleep_ms(uint32_t ms) {
    struct thread *self = current_thread;
    if (self == NULL || ms == 0) {
        return;
    }

    uint64_t frequency = timer_frequency() != 0 ? timer_frequency() : 100;
    uint64_t ticks = ((uint64_t)ms * frequency + 999) / 1000;
    if (ticks == 0) {
        ticks = 1; /* never round a positive delay down to no delay */
    }

    scheduler_block_current(timer_ticks() + ticks);
}

void thread_sleep_ticks(uint64_t ticks) {
    if (current_thread == NULL || ticks == 0) {
        return;
    }
    scheduler_block_current(timer_ticks() + ticks);
}

uint64_t thread_count(void) {
    return thread_created;
}

uint64_t thread_live_count(void) {
    /* The boot/idle thread is not created through thread_create(). */
    return thread_created - thread_finished + 1;
}
