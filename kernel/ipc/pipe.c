/*
 * EchOS — bounded kernel pipes.
 *
 * One fixed table, one fixed buffer per pipe: nothing here can grow because a
 * user program wrote a lot, and a leaked pipe shows up as pipe_live_count()
 * never returning to its baseline.
 *
 * Every read and write loop looks at the pipe state and only then blocks, with
 * interrupts disabled for both, so a wakeup cannot slip between the check and
 * the block. The wait channel is the pipe's own address.
 */

#include <echos/pipe.h>
#include <echos/process.h>
#include <echos/signal.h>
#include <echos/scheduler.h>
#include <echos/irq.h>
#include <echos/abi.h>
#include <echos/panic.h>
#include <echos/types.h>

struct pipe {
    bool used;
    uint8_t buffer[PIPE_CAPACITY];
    uint64_t head;   /* index of the oldest byte            */
    uint64_t size;   /* bytes stored                        */
    uint32_t readers;
    uint32_t writers;
};

static struct pipe pipes[PIPE_MAX];
static uint64_t live_pipes;

static uint64_t pipe_channel(const struct pipe *pipe) {
    return (uint64_t)(uintptr_t)pipe;
}

struct pipe *pipe_alloc(void) {
    uint64_t flags = irq_save_disable();
    for (uint64_t i = 0; i < PIPE_MAX; i++) {
        if (!pipes[i].used) {
            struct pipe *pipe = &pipes[i];
            pipe->used = true;
            pipe->head = 0;
            pipe->size = 0;
            pipe->readers = 0;
            pipe->writers = 0;
            live_pipes++;
            irq_restore(flags);
            return pipe;
        }
    }
    irq_restore(flags);
    return NULL;
}

static void pipe_free(struct pipe *pipe) {
    if (pipe == NULL || !pipe->used) {
        return;
    }
    pipe->used = false;
    pipe->size = 0;
    pipe->head = 0;
    pipe->readers = 0;
    pipe->writers = 0;
    if (live_pipes != 0) {
        live_pipes--;
    }
}

void pipe_add_reader(struct pipe *pipe) {
    if (pipe == NULL) {
        return;
    }
    uint64_t flags = irq_save_disable();
    pipe->readers++;
    irq_restore(flags);
}

void pipe_add_writer(struct pipe *pipe) {
    if (pipe == NULL) {
        return;
    }
    uint64_t flags = irq_save_disable();
    pipe->writers++;
    irq_restore(flags);
}

void pipe_drop_reader(struct pipe *pipe) {
    if (pipe == NULL || !pipe->used) {
        return;
    }
    uint64_t flags = irq_save_disable();
    if (pipe->readers != 0) {
        pipe->readers--;
    }
    /* Readers disappearing unblocks writers (with -EPIPE) and wakes readers
     * so one of them can observe end of file. */
    scheduler_wake_all(pipe_channel(pipe));
    if (pipe->readers == 0 && pipe->writers == 0) {
        pipe_free(pipe);
    }
    irq_restore(flags);
}

void pipe_drop_writer(struct pipe *pipe) {
    if (pipe == NULL || !pipe->used) {
        return;
    }
    uint64_t flags = irq_save_disable();
    if (pipe->writers != 0) {
        pipe->writers--;
    }
    scheduler_wake_all(pipe_channel(pipe));
    if (pipe->readers == 0 && pipe->writers == 0) {
        pipe_free(pipe);
    }
    irq_restore(flags);
}

/* Block the calling thread until the pipe changes state. */
static void pipe_wait(struct pipe *pipe, struct process *process) {
    if (process != NULL) {
        process_mark_blocked(process);
    }
    scheduler_block(pipe_channel(pipe));
    if (process != NULL) {
        process_mark_running(process);
    }
}

int64_t pipe_read(struct pipe *pipe, void *buffer, uint64_t length) {
    if (pipe == NULL || !pipe->used || buffer == NULL) {
        return -ECHOS_EINVAL;
    }
    if (length == 0) {
        return 0;
    }

    struct process *process = process_current();

    for (;;) {
        uint64_t flags = irq_save_disable();

        if (pipe->size > 0) {
            uint64_t count = pipe->size;
            if (count > length) {
                count = length;
            }
            uint8_t *target = buffer;
            for (uint64_t i = 0; i < count; i++) {
                target[i] = pipe->buffer[pipe->head];
                pipe->head = (pipe->head + 1) % PIPE_CAPACITY;
            }
            pipe->size -= count;
            scheduler_wake_all(pipe_channel(pipe));
            irq_restore(flags);
            return (int64_t)count;
        }

        if (pipe->writers == 0) {
            irq_restore(flags);
            return 0; /* end of file: no writer can ever fill it again */
        }

        if (process == NULL) {
            /* A kernel context must never block here; treat it as no data. */
            irq_restore(flags);
            return -ECHOS_EAGAIN;
        }
        /*
         * A deliverable signal ends the wait before any byte was read, so the
         * caller can return -EINTR to a boundary where the signal is taken.
         * Nothing has been consumed, so repeating the read is safe.
         */
        if (process_group_exiting(process) || signal_interrupts_syscall(process)) {
            irq_restore(flags);
            return -ECHOS_EINTR;
        }

        pipe_wait(pipe, process);
        irq_restore(flags);
    }
}

int64_t pipe_write(struct pipe *pipe, const void *buffer, uint64_t length) {
    if (pipe == NULL || !pipe->used || buffer == NULL) {
        return -ECHOS_EINVAL;
    }
    if (length == 0) {
        return 0;
    }

    struct process *process = process_current();
    const uint8_t *source = buffer;

    for (;;) {
        uint64_t flags = irq_save_disable();

        if (pipe->readers == 0) {
            irq_restore(flags);
            return -ECHOS_EPIPE;
        }

        if (pipe->size < PIPE_CAPACITY) {
            uint64_t space = PIPE_CAPACITY - pipe->size;
            uint64_t count = length;
            if (count > space) {
                count = space;
            }
            for (uint64_t i = 0; i < count; i++) {
                uint64_t tail = (pipe->head + pipe->size) % PIPE_CAPACITY;
                pipe->buffer[tail] = source[i];
                pipe->size++;
            }
            scheduler_wake_all(pipe_channel(pipe));
            irq_restore(flags);
            return (int64_t)count;
        }

        /* The process bounce buffer is shared across Linux workers.
         * Never sleep with a pending write another worker could replace. */
        if (process == NULL || process_has_workers(process)) {
            irq_restore(flags);
            return -ECHOS_EAGAIN;
        }
        if (signal_interrupts_syscall(process)) {
            irq_restore(flags);
            return -ECHOS_EINTR;
        }

        pipe_wait(pipe, process);
        irq_restore(flags);
    }
}

uint64_t pipe_live_count(void) {
    uint64_t flags = irq_save_disable();
    uint64_t count = live_pipes;
    irq_restore(flags);
    return count;
}

uint64_t pipe_pending(const struct pipe *pipe) {
    if (pipe == NULL || !pipe->used) {
        return 0;
    }
    return pipe->size;
}

bool pipe_read_ready(const struct pipe *pipe) {
    return pipe && (pipe_pending(pipe) || !pipe->writers);
}

bool pipe_has_readers(const struct pipe *pipe) {
    return pipe && pipe->readers;
}

bool pipe_has_writers(const struct pipe *pipe) {
    return pipe && pipe->writers;
}
