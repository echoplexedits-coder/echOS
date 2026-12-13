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
/*
 * Signals, job control and the terminal live in their own header, but they are
 * part of the same system interface: a program that includes <echos/unistd.h>
 * gets the whole of it.
 */
#include <echos/signal.h>

/* Raw traps: number, three or four arguments, the kernel's raw return value. */
long echos_syscall3(long number, long a1, long a2, long a3);
long echos_syscall4(long number, long a1, long a2, long a3, long a4);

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

/*
 * Open a file by absolute path. `flags` is O_RDONLY, O_WRONLY or O_RDWR, plus
 * any of O_CREAT, O_EXCL, O_TRUNC and O_APPEND (see <echos/abi.h>). Returns a
 * descriptor, or -1 with errno: ENOENT without O_CREAT, EEXIST for
 * O_CREAT|O_EXCL on an existing file, EISDIR for a directory, EROFS on a
 * read-only filesystem, EINVAL for a flag combination that cannot be honoured.
 */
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

/* The kernel network stack's live configuration and counters (Milestone 20's
 * desktop indicator reads it). */
int netinfo(struct echos_netinfo *info);

/* ---- Milestone 20: the user-space graphics architecture ------------------- */

/*
 * Create an anonymous shared surface of `size` bytes. The id is passed to the
 * graphics server in a window request; whoever maps it shares the same frames.
 * Returns the id or -1 with errno.
 */
int shm_create(const char *name, size_t size);

/* Map a shared surface into this process; *address receives its base. */
int shm_attach(int id, void **address);

/* Copy one message to the process `pid`. The kernel stamps the sender id, so
 * a receiver always knows who is talking. Returns bytes sent or -1. */
int msg_send(int pid, const void *data, size_t length);

/* Pop one queued message: 1 when one was stored, 0 when none is waiting. */
int msg_recv(struct echos_msg *message);

/* The graphics server's pid, or 0 when no graphics session is running. */
int gfx_server(void);

/* The framebuffer this session was started with. */
int screen_info(struct echos_screeninfo *info);
int gpu_available(void);
int gpu_present(void);
int gpu_present_region(int x, int y, int w, int h);

/* Map the framebuffer (the graphics server only; errno EPERM otherwise). */
int screen_map(void);

/* One PS/2 event for the graphics server: 1 stored, 0 when none is waiting. */
int input_poll(struct echos_input_event *event);

/* Non-consuming echOS readiness mask. pipe_fd is ignored unless POLL_PIPE
 * is set. A zero timeout probes once. Returns ready bits, zero, or -1. */
int poll(unsigned events, int pipe_fd, uint64_t timeout_ticks);

/*
 * Wait until an event is queued instead of polling for one. Returns 1 with the
 * event, 0 when `ticks` passed or one of the caller's own messages is waiting
 * (so a server can block on "input or work" in one call), and -1 with errno.
 * A `ticks` of 0 waits with no deadline.
 */
int input_wait(struct echos_input_event *event, uint64_t ticks);

/* Create a pipe; fds[0] reads, fds[1] writes. */
int pipe(int fds[2]);
int dup2(int oldfd, int newfd);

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

/* ---- Milestone 11: memory, time, process groups, metadata ---------------- */

/*
 * mmap(): an anonymous private mapping. `addr` is a hint (NULL lets the kernel
 * choose); `length` is rounded up to pages; `prot` is ECHOS_PROT_*; `flags`
 * must contain MAP_PRIVATE|MAP_ANONYMOUS. Pages are allocated on first touch,
 * zero-filled, so a mapping costs no physical memory until it is used. Returns
 * the base address, or MAP_FAILED with errno (ENOMEM, EINVAL, ENOTSUP).
 */
void *mmap(void *addr, size_t length, int prot, int flags);

/* Release a mapping (or part of one): the pages that exist are unmapped and
 * the area is shrunk or split. Pages never touched need no release. */
int munmap(void *addr, size_t length);

/* Change the permissions of a whole mapping. Making a copy-on-write page
 * writable gives this process its own copy immediately. */
int mprotect(void *addr, size_t length, int prot);

#define MAP_FAILED ((void *)-1)

/* Physical allocator counters and diagnostics (struct echos_memstats). */
int memstats(struct echos_memstats *out);

/* System identity (struct echos_utsname): sysname, release, version, machine. */
int uname(struct echos_utsname *out);

/* Monotonic time. clock id 0 is time since the clock source started, id 1 is
 * time since boot; neither can step backwards. There is no wall clock: asking
 * for anything else fails with EINVAL rather than inventing a date. */
int clock_gettime(int clock_id, struct echos_timespec *out);

/* Sleep for at least the requested interval, rounded up to whole ticks. */
int nanosleep(const struct echos_timespec *request);

/* Process group of the calling process. */
int getpgrp(void);

/* Move a process (self or a child) into a process group. pgid 0 means "use the
 * target's own pid". Only a process its own parent can name may be moved. */
int setpgid(int pid, int pgid);

/* Scheduling priority: higher runs first, range THREAD_PRIORITY_MIN..MAX (the
 * ABI exposes 0..31 mirroring the kernel's classes). */
int getprio(void);
int setprio(int priority);

/* Scheduler counters (struct echos_schedstat). */
int schedstat(struct echos_schedstat *out);

/* Metadata of an open descriptor, or of a path. */
int fstat(int fd, struct echos_stat *out);
int stat(const char *path, struct echos_stat *out);

/* ---- Milestone 15: filesystem mutation ---------------------------------- */

/* Create a directory (the parent must exist). */
int mkdir(const char *path);

/* Remove a file, releasing its clusters. Fails with EISDIR on a directory. */
int unlink(const char *path);

/* Remove an empty directory; ENOTEMPTY when it still holds entries. */
int rmdir(const char *path);

/* Rename within one directory. EXDEV when the two parents differ: this
 * filesystem has no atomic cross-directory move. */
int rename(const char *from, const char *to);

/* Ask the storage stack to flush its caches to the medium. */
int sync(void);

/* ---- Milestone 18: sessions --------------------------------------------- */

/*
 * setsid(): start a new session with this process as its leader. Its pid
 * becomes its process group and session id, and it loses any controlling
 * terminal. Refused with EPERM when the caller is already a group leader with
 * other members. Returns the new session id or -1.
 */
int setsid(void);

#endif /* ECHOS_USER_UNISTD_H */
