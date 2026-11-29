/* EchOS — kernel threads (Milestone 7) */
#ifndef ECHOS_THREAD_H
#define ECHOS_THREAD_H

#include <echos/types.h>

#define THREAD_STACK_SIZE (8 * 1024)

/* RFLAGS for a brand new thread: reserved bit 1 plus IF. */
#define THREAD_INITIAL_RFLAGS 0x202ULL

enum thread_state {
    THREAD_READY,
    THREAD_RUNNING,
    THREAD_BLOCKED,
    THREAD_DEAD,
};

/*
 * Saved context. Only callee-saved registers need to be preserved: a switch
 * always happens at a normal C call boundary (inside schedule()), so the
 * caller-saved set is already spilled by the compiler.
 *
 * RFLAGS is part of the context so that a thread keeps its own interrupt
 * state across switches. That is what lets a newly created thread start with
 * interrupts enabled even when it is first switched in from inside the timer
 * interrupt handler.
 */
struct thread_context {
    uint64_t rbx;
    uint64_t rbp;
    uint64_t r12;
    uint64_t r13;
    uint64_t r14;
    uint64_t r15;
    uint64_t rsp;
    uint64_t rip;
    uint64_t rflags;
};

struct thread {
    struct thread_context context;
    uint32_t id;
    enum thread_state state;
    const char *name;
    void (*entry)(void *arg);
    void *arg;
    uint8_t *stack_base;   /* NULL for the boot/idle thread */
    uint64_t stack_size;
    uint64_t wake_tick;    /* timer tick at which a blocked thread wakes */
    struct thread *next;   /* ready queue link, then zombie list link */
    struct thread *sleep_next;
    /*
     * Wait channel (Milestone 9). A thread blocked on a condition -- a child
     * exiting, pipe space, console input -- is not on the ready queue and not
     * on the sleep list: it sits on the scheduler's wait list tagged with the
     * address of the object it is waiting for, and any thread that changes
     * that object's state calls scheduler_wake_all() with the same address.
     * No busy-waiting and no lost wakeups: the state check and the block
     * happen under one interrupt-disabled critical section.
     */
    struct thread *wait_next;
    uint64_t wait_channel;
    /*
     * Physical PML4 the thread runs on; 0 means the kernel space. The
     * scheduler loads it on every switch, and the TSS RSP0 is set to the top
     * of the thread's own stack so a ring 3 -> ring 0 transition lands there.
     */
    uint64_t space;
    void (*on_reap)(void *owner); /* called once the thread has been reaped */
    void *owner;
};

/* Create a kernel thread with its own stack; enqueued on the ready queue. */
struct thread *thread_create(const char *name, void (*entry)(void *arg),
                             void *arg);

/*
 * Same, but *not* enqueued, so the caller can finish filling in the thread
 * (space, on_reap, owner) without it becoming runnable in the middle of that
 * setup. thread_start() enqueues it.
 */
struct thread *thread_create_pending(const char *name, void (*entry)(void *arg),
                                     void *arg);
void thread_start(struct thread *thread);

/* Never returns: marks the thread dead and releases the CPU. */
void thread_exit(void);

/* Hand the CPU to the next ready thread (voluntary switch point). */
void thread_yield(void);

/* Block the calling thread for at least `ms` milliseconds. */
void thread_sleep_ms(uint32_t ms);

/* Block the calling thread for at least `ticks` timer ticks. */
void thread_sleep_ticks(uint64_t ticks);

struct thread *thread_current(void);

/* Threads created with thread_create() since boot. */
uint64_t thread_count(void);

/* Threads not yet finished, including the boot/idle thread. */
uint64_t thread_live_count(void);

/* Current running thread; written by the scheduler. */
extern struct thread *current_thread;

/* Assembly context switch: save prev, restore next. */
void context_switch(struct thread *prev, struct thread *next);

#endif /* ECHOS_THREAD_H */
