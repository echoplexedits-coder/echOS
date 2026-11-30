/*
 * EchOS — the shared kernel/user ABI.
 *
 * This header is the single authoritative definition of everything both sides
 * of the ring 3 boundary must agree on: syscall numbers, the register
 * convention, error codes and the layout of the initial process stack. It is
 * included by the kernel (through -Iinclude) and by user programs (the same
 * -Iinclude), so a number can never drift between them.
 *
 * It must stay dependency-free: no kernel headers, no libc, only the integer
 * types from the compiler.
 */
#ifndef ECHOS_ABI_H
#define ECHOS_ABI_H

/* ------------------------------------------------------------------------- */
/* System call numbers                                                       */
/* ------------------------------------------------------------------------- */

/*
 * Convention (identical to the Milestone 7 interface):
 *
 *   rax = syscall number
 *   rdi, rsi, rdx = arguments 1-3
 *   r10, r8, r9   = arguments 4-6 (reserved; no current call uses them)
 *   result        = rax
 *
 * The kernel writes the result back into the saved frame and iretq returns it
 * to ring 3. A result >= 0 is success; a result in [-1, -4095] is -errno.
 */
#define SYS_EXIT     0 /* exit(code)              - never returns            */
#define SYS_WRITE    1 /* write(fd, buffer, len)  - bytes written or -errno */
#define SYS_GETTICKS 2 /* getticks()              - timer ticks since boot  */
#define SYS_GETPID   3 /* getpid()                - the calling process's id*/
#define SYS_OPEN     4 /* open(path, flags)       - fd or -errno            */
#define SYS_READ     5 /* read(fd, buffer, len)   - bytes read or -errno    */
#define SYS_CLOSE    6 /* close(fd)               - 0 or -errno             */
#define SYS_FORK     7 /* fork()                  - child pid in parent, 0 in child */
#define SYS_EXEC     8 /* exec(path, argv)        - never returns on success */
#define SYS_WAIT     9 /* wait(pid, &status)      - child pid or -errno     */
#define SYS_SLEEP   10 /* sleep(ticks)            - 0 after at least ticks  */
#define SYS_YIELD   11 /* yield()                 - 0                      */
#define SYS_PIPE    12 /* pipe(int fds[2])        - 0 or -errno             */
#define SYS_GETINFO 13 /* getinfo(index, &info)   - 1, 0 at end, or -errno   */
#define SYS_GETPPID 14 /* getppid()               - parent pid, 0 for none   */
#define SYS_OPENDIR 15 /* opendir(path)           - directory fd or -errno   */
#define SYS_READDIR 16 /* readdir(fd, &entry)     - 1, 0 at end, or -errno   */
#define SYS_MEMINFO 17 /* meminfo(&meminfo)       - 0 or -errno             */
#define SYS_CLEAR   18 /* clear()                 - 0 (clears the console)  */

/*
 * Milestone 11. Same convention, with the fourth argument in r10 (the x86_64
 * syscall register, kept even though this kernel enters through int 0x80 so
 * the ABI stays portable to a SYSCALL gate later).
 */
#define SYS_MMAP       19 /* mmap(addr, len, prot, flags) - base or -errno  */
#define SYS_MUNMAP     20 /* munmap(addr, len)       - 0 or -errno            */
#define SYS_MPROTECT   21 /* mprotect(addr, len, prot) - 0 or -errno         */
#define SYS_MEMSTATS   22 /* memstats(&stats)        - 0 or -errno            */
#define SYS_UNAME      23 /* uname(&uts)             - 0 or -errno            */
#define SYS_CLOCKGETTIME 24 /* clock_gettime(id, &ts) - 0 or -errno          */
#define SYS_NANOSLEEP  25 /* nanosleep(&ts)          - 0 or -errno            */
#define SYS_GETPGRP    26 /* getpgrp()               - process group id       */
#define SYS_SETPGID    27 /* setpgid(pid, pgid)      - 0 or -errno            */
#define SYS_GETPRIO    28 /* getprio()               - scheduling priority    */
#define SYS_SETPRIO    29 /* setprio(prio)           - 0 or -errno            */
#define SYS_SCHEDSTAT  30 /* schedstat(&stats)       - 0 or -errno            */
#define SYS_FSTAT      31 /* fstat(fd, &stat)        - 0 or -errno            */
#define SYS_STAT       32 /* stat(path, &stat)       - 0 or -errno            */
#define SYS_DUP2       33 /* dup2(oldfd, newfd)      - newfd or -errno         */

/*
 * Milestone 15: filesystem mutation. The existing calls gained flags (open)
 * and file support (write, read, fstat); these four are genuinely new
 * operations. Same convention as everything else.
 */
#define SYS_MKDIR      34 /* mkdir(path)             - 0 or -errno            */
#define SYS_UNLINK     35 /* unlink(path)            - 0 or -errno            */
#define SYS_RMDIR      36 /* rmdir(path)             - 0 or -errno            */
#define SYS_RENAME     37 /* rename(from, to)        - 0 or -errno            */
#define SYS_SYNC       38 /* sync()                  - 0 or -errno            */
#define SYS_SYSCALL_COUNT 39

/* `int 0x80` is the only gate with DPL 3. */
#define SYS_VECTOR 0x80

/*
 * Largest buffer one SYS_READ/SYS_WRITE may name. The kernel copies through a
 * per-process bounce buffer, so a descriptor that blocks (a pipe, the console)
 * cannot have its buffer overwritten by another process while it waits; that
 * is also why the limit is a full page and not a console line.
 */
#define SYS_IO_MAX 4096
#define SYS_WRITE_MAX SYS_IO_MAX
#define SYS_READ_MAX SYS_IO_MAX

/* Longest path SYS_OPEN/SYS_EXEC/SYS_OPENDIR accept, including the NUL. */
#define SYS_PATH_MAX 128

/* Most arguments SYS_EXEC accepts (including argv[0]). */
#define SYS_ARG_MAX 8

/* Largest single sleep SYS_SLEEP accepts, in ticks (one hour at 100 Hz). */
#define SYS_SLEEP_MAX 360000ULL

/*
 * The PIT runs at 100 Hz, so one timer tick is 10 ms. Every duration in the
 * ABI is counted in ticks; the user runtime's sleep_ms() converts with this
 * constant and rounds up, so it never sleeps for less than asked.
 */
#define ECHOS_TIMER_HZ 100ULL
#define ECHOS_TICK_MS  10ULL

/* ------------------------------------------------------------------------- */
/* open() flags                                                              */
/* ------------------------------------------------------------------------- */

/*
 * open() flags. The values are the traditional Linux ones so a program can
 * carry its habits over; only these bits are understood, and any other bit is
 * refused with EINVAL rather than ignored.
 */
#define O_RDONLY 0x0000
#define O_WRONLY 0x0001
#define O_RDWR   0x0002
#define O_ACCMODE 0x0003
#define O_CREAT  0x0040
#define O_EXCL   0x0080
#define O_TRUNC  0x0200
#define O_APPEND 0x0400

/* Every flag bit this kernel accepts in open(). */
#define ECHOS_O_SUPPORTED \
    (O_WRONLY | O_RDWR | O_CREAT | O_EXCL | O_TRUNC | O_APPEND)

/* ------------------------------------------------------------------------- */
/* mmap() / mprotect() (Milestone 11)                                        */
/* ------------------------------------------------------------------------- */

#define ECHOS_PROT_NONE  0x0
#define ECHOS_PROT_READ  0x1
#define ECHOS_PROT_WRITE 0x2
#define ECHOS_PROT_EXEC  0x4

#define ECHOS_MAP_PRIVATE   0x02
#define ECHOS_MAP_FIXED     0x10
#define ECHOS_MAP_ANONYMOUS 0x20

/* Map flags this kernel accepts. Anything else -- file-backed mappings, MAP_
 * SHARED -- is refused with ENOTSUP rather than half-implemented: the VFS has
 * no page cache to back a file mapping, and a private mapping of file contents
 * would be a lie about what the program is looking at. */
#define ECHOS_MAP_SUPPORTED (ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS)

/* Clock ids for SYS_CLOCKGETTIME. There is no RTC driver, so there is no
 * realtime clock to report; asking for it is an explicit error, never a
 * fabricated date. */
#define ECHOS_CLOCK_MONOTONIC 0
#define ECHOS_CLOCK_UPTIME    1

/* ------------------------------------------------------------------------- */
/* Error numbers                                                             */
/* ------------------------------------------------------------------------- */

/*
 * Syscalls return the negative of these values, so `ret < 0` is an error and
 * `-ret` names it. The numbers follow the traditional x86 Linux values; only
 * the ones the kernel can actually produce are listed.
 */
#define ECHOS_EPERM   1  /* operation not permitted                      */
#define ECHOS_ENOENT  2  /* no such file or directory                    */
#define ECHOS_EIO     5  /* filesystem or device read failed             */
#define ECHOS_E2BIG   7  /* argument list too long for the new stack     */
#define ECHOS_ENOEXEC 8  /* executable format not understood             */
#define ECHOS_EBADF   9  /* not an open file descriptor                  */
#define ECHOS_ECHILD  10 /* no such child process to wait for            */
#define ECHOS_EAGAIN  11 /* no free process slot right now               */
#define ECHOS_ENOMEM  12 /* out of physical memory / address space       */
#define ECHOS_EFAULT  14 /* user pointer not mapped, or not user memory  */
#define ECHOS_ENOTDIR 20 /* path is not a directory                      */
#define ECHOS_EISDIR  21 /* path names a directory                       */
#define ECHOS_EPIPE   32 /* no process holds the other end of the pipe   */
#define ECHOS_EINVAL  22 /* argument out of range or address misaligned  */
#define ECHOS_ENOSYS  38 /* syscall number not implemented               */
#define ECHOS_ENOTSUP 95 /* operation not supported by this filesystem   */
#define ECHOS_EEXIST  17 /* file or directory already exists             */
#define ECHOS_EXDEV   18 /* cross-directory move, not supported          */
#define ECHOS_ENOTEMPTY 39 /* directory is not empty                     */
#define ECHOS_EROFS   30 /* filesystem is mounted read-only              */
#define ECHOS_EFBIG   27 /* file too large for this filesystem           */
#define ECHOS_ENAMETOOLONG 36 /* name does not fit the filesystem         */
#define ECHOS_ENOSPC  28 /* no space left on the device                  */
#define ECHOS_ERANGE  34 /* result or argument out of range              */
#define ECHOS_ESRCH   3  /* no such process                              */
#define ECHOS_ENODEV  19 /* no such device                               */

/* ------------------------------------------------------------------------- */
/* File descriptors                                                          */
/* ------------------------------------------------------------------------- */

#define ECHOS_FD_STDIN  0
#define ECHOS_FD_STDOUT 1
#define ECHOS_FD_STDERR 2
#define ECHOS_FD_MAX    16 /* per process, including the three standard ones */

/* ------------------------------------------------------------------------- */
/* Auxiliary vector                                                          */
/* ------------------------------------------------------------------------- */

#define AT_NULL   0 /* end of the vector                                 */
#define AT_PHDR   3 /* address of the program header table in this process*/
#define AT_PHENT  4 /* size of one program header entry                  */
#define AT_PHNUM  5 /* number of program header entries                  */
#define AT_PAGESZ 6 /* page size (4096)                                  */
#define AT_BASE   7 /* interpreter base: 0, there is no dynamic linker   */
#define AT_ENTRY  9 /* entry point of the program                        */

/* ------------------------------------------------------------------------- */
/* Process address space layout                                              */
/* ------------------------------------------------------------------------- */

/*
 * Both constants are part of the ABI: an executable that wants to be loadable
 * has to place its segments inside the program window, and the stack always
 * lives at the same high address. The window stops far below the stack so a
 * large program can never grow into it.
 *
 *   0x0000000000400000  ELF_LOAD_MIN  lowest loadable address
 *   0x0000000040000000  ELF_LOAD_MAX  end of the program window (exclusive)
 *   0x00007FFFFFFF0000  USER_STACK_BASE
 *   0x00007FFFFFFFF000  USER_STACK_TOP  == initial rsp neighbourhood
 *   (one unmapped guard page below the stack catches overflow)
 */
#define ELF_LOAD_MIN   0x0000000000400000ULL
#define ELF_LOAD_MAX   0x0000000040000000ULL
#define USER_STACK_SIZE 0x0000000000004000ULL /* 16 KiB */
#define USER_STACK_TOP  0x00007FFFFFFFF000ULL
#define USER_STACK_BASE (USER_STACK_TOP - USER_STACK_SIZE)

/*
 * Upper bound on what the initial-stack builder will place between USER_STACK_
 * TOP and the first pointer: strings + pointer arrays + auxv. It exists so a
 * too-long argument list fails with -ENOMEM instead of being truncated or
 * running into unmapped memory.
 */
#define USER_STACK_HEADROOM 0x0000000000003000ULL /* 12 KiB of the 16 KiB */

/* ------------------------------------------------------------------------- */
/* Structures shared with user space                                        */
/* ------------------------------------------------------------------------- */

/* SYS_GETINFO: one process, as the shell's ps command sees it. */
struct echos_procinfo {
    uint32_t pid;
    uint32_t ppid;   /* 0 when the process has no parent             */
    uint32_t state;  /* ECHOS_PROC_* below                          */
    uint32_t pad0;
    char name[32];   /* NUL-terminated, truncated if longer          */
    uint64_t exit_status; /* 0 until the process has exited          */
    uint64_t ticks;       /* timer ticks since the process started   */
};

enum echos_process_state {
    ECHOS_PROC_CREATED = 0,
    ECHOS_PROC_READY,
    ECHOS_PROC_RUNNING,
    ECHOS_PROC_BLOCKED,
    ECHOS_PROC_ZOMBIE,
    ECHOS_PROC_REAPED,
};

/* SYS_READDIR: one directory entry. */
#define ECHOS_DIRENT_NAME_MAX 64
enum echos_dirent_type {
    ECHOS_DIRENT_FILE = 0,
    ECHOS_DIRENT_DIRECTORY = 1,
};
struct echos_dirent {
    char name[ECHOS_DIRENT_NAME_MAX];
    uint32_t type;  /* enum echos_dirent_type */
    uint32_t pad0;
    uint64_t size;  /* bytes, 0 for a directory */
};

/* SYS_STAT/SYS_FSTAT: metadata of one file or directory. There is no
 * permission model yet and no timestamps are recorded, so mode is a type, not
 * a permission bitmap, and the time fields are deliberately absent instead of
 * being filled with zeroes that would look like real timestamps. */
#define ECHOS_STAT_FILE 0u
#define ECHOS_STAT_DIRECTORY 1u
struct echos_stat {
    uint32_t type;  /* ECHOS_STAT_*                        */
    uint32_t pad0;
    uint64_t size;  /* bytes; 0 for a directory            */
    uint64_t inode; /* 0: the filesystem exposes no inode numbers */
};

/* SYS_UNAME: identity of the running system. All fields NUL-terminated. */
struct echos_utsname {
    char sysname[16];   /* "EchOS"        */
    char release[16];   /* "0.1"          */
    char version[32];   /* milestone       */
    char machine[16];   /* "x86_64"        */
};

/* SYS_CLOCKGETTIME / SYS_NANOSLEEP: a point or an interval on the monotonic
 * clock. `seconds` and `nanoseconds` are signed so the syscall can reject
 * negative intervals instead of wrapping them into a long sleep. */
struct echos_timespec {
    int64_t seconds;
    int64_t nanoseconds;
};

/* SYS_SCHEDSTAT: real scheduler counters (see kernel/sched/scheduler.c). */
struct echos_schedstat {
    uint64_t switches;
    uint64_t preemptions;
    uint64_t yields;
    uint64_t blocks;
    uint64_t wakeups;
    uint64_t sleeps;
    uint64_t idle_ticks;
    uint64_t max_ready;
    uint64_t reaped;
    uint64_t threads;     /* threads created since boot            */
    uint64_t live_threads;/* threads not yet finished              */
    uint64_t priority;    /* the calling thread's priority         */
};

/* SYS_MEMSTATS: the physical allocator's own view, including the diagnostics
 * that make a leak or a double free visible from ring 3. */
struct echos_memstats {
    uint64_t frames_total;
    uint64_t frames_free;
    uint64_t frames_used;
    uint64_t frames_peak;
    uint64_t frames_shared;   /* mapped by more than one space */
    uint64_t alloc_calls;
    uint64_t release_calls;
    uint64_t double_frees;    /* refused releases, zero on a healthy boot */
    uint64_t out_of_memory;
    uint64_t largest_free_run;/* frames                     */
    uint64_t user_frames;     /* every user-space frame: leaves and tables */
    uint64_t user_tables;     /* page-table frames inside the count above */
    uint64_t user_spaces;
    uint64_t page_size;
    uint64_t tick_hz;
};

/* SYS_MEMINFO: real counters, never estimates. */
struct echos_meminfo {
    uint64_t frames_total; /* physical frames managed by the allocator   */
    uint64_t frames_free;  /* frames available right now                 */
    uint64_t user_frames;  /* frames owned by user address spaces        */
    uint64_t user_spaces;  /* live user address spaces                   */
    uint64_t heap_used;    /* kernel heap bytes in use                   */
    uint64_t heap_free;    /* kernel heap bytes available                */
    uint64_t tick_hz;      /* timer frequency                            */
    uint64_t processes;    /* processes created since boot               */
    uint64_t threads;      /* threads created since boot                 */
};

#endif /* ECHOS_ABI_H */
