/*
 * EchOS — user-space system call interface.
 *
 * Thin wrappers around `int 0x80`. Nothing here is a libc: this is the whole
 * of the system interface a native EchOS program gets, and every wrapper is a
 * single trap plus an errno translation.
 *
 * Conventions, identical on both sides of the boundary (see <echos/abi.h>):
 *   - arguments in rdi, rsi, rdx; number in rax; result in rax
 *   - a result >= 0 is success
 *   - a result in [-1, -4095] is -errno; the wrappers return -1 and set
 *     `errno`, so `if (write(...) < 0)` sees a normal C error
 *
 * Milestone 9 adds the process lifecycle (fork, execv, waitpid), the clock
 * (sleep_ticks, sleep_ms, yield), pipes, process information, directory
 * enumeration and memory statistics. Every one of them is a real syscall.
 */
#ifndef ECHOS_USER_UNISTD_H
#define ECHOS_USER_UNISTD_H

#include <echos/types.h>
#include <echos/abi.h>
#include <echos/errno.h>

/* Raw trap: number, three arguments, the kernel's raw return value. */
long echos_syscall3(long number, long a1, long a2, long a3);

/* Terminate this process; the status is delivered to the parent's waitpid()
 * (or recorded by the kernel when nothing can collect it). Never returns. */
__attribute__((noreturn)) void exit(int status);

/* Write to a file descriptor (0, 1 and 2 are the console). */
ssize_t write(int fd, const void *buffer, size_t length);

/*
 * Read from a descriptor. fd 0 is line-buffered console input (blocks until a
 * line is ready); a pipe read may block or return 0 at end of file; a file
 * read returns 0 at end of file.
 */
ssize_t read(int fd, void *buffer, size_t length);

/* Open a file by absolute path. The filesystem is read-only, so flags must be
 * O_RDONLY and anything else fails with EINVAL. */
int open(const char *path, int flags);

/* Release a descriptor. Closing 0/1/2 is allowed and only frees the slot. */
int close(int fd);

/* Process id assigned by the kernel (1, 2, 3, ...; never reused). */
int getpid(void);

/* Parent's pid, or 0 when the kernel created this process or adopted it. */
int getppid(void);

/*
 * fork(): the calling process becomes two. The parent returns the child's pid;
 * the child returns 0 with a private copy of every user page and a copy of the
 * descriptor table. Returns -1 with errno on failure (EAGAIN: no free process
 * slot, ENOMEM: no memory for the copy).
 */
int fork(void);

/*
 * execv(): replace this process's image, keeping its pid and descriptors.
 * `argv` is a NULL-terminated array with at least argv[0]; `path` must be
 * absolute. On success this never returns. On failure it returns -1 with errno
 * and the current image is untouched (ENOENT, ENOEXEC, EISDIR, E2BIG, ENOMEM).
 */
int execv(const char *path, char *const argv[]);

/*
 * waitpid(): collect one child. `pid` > 0 waits for that child, `pid` < 0
 * waits for any child. Blocks (without consuming CPU) until the child exits.
 * Returns the child's pid and stores its status in `*status` when `status` is
 * not NULL. Returns -1 with ECHILD when there is no such child to wait for.
 */
int waitpid(int pid, uint64_t *status);

/* wait(): collect any child. */
int wait(uint64_t *status);

/* Sleep for at least `ticks` timer ticks (100 per second). 0 returns at once;
 * the maximum accepted value is SYS_SLEEP_MAX ticks. Never busy-waits. */
int sleep_ticks(uint64_t ticks);

/* Sleep for at least `milliseconds`, rounded up to whole ticks. */
int sleep_ms(uint64_t milliseconds);

/* Give the CPU to another runnable thread now. */
int yield(void);

/* Create a pipe; fds[0] reads, fds[1] writes. */
int pipe(int fds[2]);

/* The `index`-th live process, in a `struct echos_procinfo` (<echos/abi.h>).
 * Returns 1 when an entry was stored, 0 at the end of the table, -1 with
 * errno on a bad buffer. */
int getinfo(unsigned index, struct echos_procinfo *out);

/* Open a directory for enumeration. Returns a descriptor or -1 (ENOENT,
 * ENOTDIR). The descriptor is closed with close(). */
int opendir(const char *path);

/* One directory entry: 1 stored, 0 at end of directory, -1 with errno. */
int readdir(int fd, struct echos_dirent *entry);

/* Real memory counters, in a `struct echos_meminfo` (<echos/abi.h>). */
int meminfo(struct echos_meminfo *out);

/* Clear the console. */
int console_clear(void);

/* Timer ticks (100 Hz) since boot, from the PIT. */
uint64_t getticks(void);

/* Millisecond-granularity view of getticks(). */
uint64_t uptime_ms(void);

/* Name of a process state, for logs and the shell's ps. */
const char *process_state_name(uint32_t state);

#endif /* ECHOS_USER_UNISTD_H */
