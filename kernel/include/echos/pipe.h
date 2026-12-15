/* EchOS — bounded kernel pipes (Milestone 9) */
#ifndef ECHOS_PIPE_H
#define ECHOS_PIPE_H

#include <echos/types.h>

/*
 * A pipe is a bounded ring buffer with two ends. It is created by pipe() and
 * referenced by file descriptors: each open read end and each open write end
 * holds one reference, and the pipe is freed when the last of both is closed.
 * fork() duplicates those references, so a pipe outlives a single process if
 * the other side (or a child) still holds an end -- which is exactly what a
 * shell pipeline needs.
 *
 * Blocking is done through the scheduler's wait channel keyed on the pipe's
 * address: a reader with nothing to read and a writer with no space parks
 * itself, and every state change (data written, data read, end closed) wakes
 * all waiters. Nothing spins.
 *
 * Multiple readers or writers are allowed. A byte written once is delivered to
 * exactly one reader, in order; a line is never interleaved with another
 * writer's bytes at less than the granularity of one write call.
 */

#define PIPE_MAX 16
#define PIPE_CAPACITY 1024

struct pipe;

/* A fresh pipe with no ends open, or NULL when all PIPE_MAX are in use. */
struct pipe *pipe_alloc(void);

/* Each close of an end calls the matching drop function exactly once. */
void pipe_add_reader(struct pipe *pipe);
void pipe_add_writer(struct pipe *pipe);
void pipe_drop_reader(struct pipe *pipe);
void pipe_drop_writer(struct pipe *pipe);

/*
 * Read up to `length` bytes, in order. Blocks while the pipe is empty and at
 * least one writer exists; returns 0 at end of file (every writer closed).
 * Returns a negative -errno only for bad arguments.
 */
int64_t pipe_read(struct pipe *pipe, void *buffer, uint64_t length);

/*
 * Write up to `length` bytes. If the pipe is full the caller blocks until a
 * reader frees space; a partial write is possible and is reported honestly.
 * Returns -EPIPE when no reader is left, and wakes the writer if the last
 * reader closes while it waits.
 */
int64_t pipe_write(struct pipe *pipe, const void *buffer, uint64_t length);

/* Pipes currently alive (for the leak counters). */
uint64_t pipe_live_count(void);

/* Bytes waiting to be read, for diagnostics and tests. */
bool pipe_has_readers(const struct pipe *pipe);
bool pipe_has_writers(const struct pipe *pipe);
bool pipe_read_ready(const struct pipe *pipe);
uint64_t pipe_pending(const struct pipe *pipe);

#endif /* ECHOS_PIPE_H */
