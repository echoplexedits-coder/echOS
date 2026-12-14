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
#include <echos/syscall_numbers.h>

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

/* Clock ids for SYS_CLOCKGETTIME. Calendar time is available via SYS_RTC. */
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
#define ECHOS_EBUSY   16 /* the resource is owned by another process     */
#define ECHOS_EPROTO  71 /* a reply that does not answer the request    */
#define ECHOS_ETIMEDOUT 110 /* the server did not answer in time         */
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
#define ECHOS_EINTR   4  /* a blocking operation was interrupted         */
#define ECHOS_ENODEV  19 /* no such device                               */
#define ECHOS_ENOTTY  25 /* descriptor is not a terminal                 */
#define ECHOS_ERESTART 85 /* internal: no call is auto-restarted         */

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
#define AT_BASE   7 /* interpreter base, zero for a static image   */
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

/* ------------------------------------------------------------------------- */
/* Signals (Milestone 18)                                                    */
/* ------------------------------------------------------------------------- */

/*
 * Signals are 1-based; 0 means "no signal" and is only valid to kill() as an
 * existence check. NSIG is the size of the signal set, so the highest valid
 * signal is NSIG-1 and every set fits in a 32-bit word.
 *
 * Supported: SIGHUP, SIGINT, SIGQUIT, SIGILL, SIGTRAP, SIGABRT, SIGBUS,
 * SIGFPE, SIGKILL, SIGUSR1, SIGSEGV, SIGUSR2, SIGPIPE, SIGALRM, SIGTERM,
 * SIGCHLD, SIGCONT, SIGSTOP, SIGTSTP, SIGTTIN, SIGTTOU, SIGWINCH.
 * Not implemented (and never generated): SIGURG, SIGXCPU, SIGXFSZ, SIGVTALRM,
 * SIGPROF, SIGSYS and the realtime range.
 */
#define ECHOS_NSIG 32

#define SIGHUP   1  /* controlling terminal hung up        - terminate  */
#define SIGINT   2  /* interrupt (^C)                     - terminate  */
#define SIGQUIT  3  /* quit (^\\)                         - terminate  */
#define SIGILL   4  /* illegal instruction                 - terminate  */
#define SIGTRAP  5  /* trace/breakpoint trap               - terminate  */
#define SIGABRT  6  /* abort()                             - terminate  */
#define SIGBUS   7  /* bus error                           - terminate  */
#define SIGFPE   8  /* arithmetic exception                - terminate  */
#define SIGKILL  9  /* kill: uncatchable, unblockable      - terminate  */
#define SIGUSR1  10 /* application-defined 1               - terminate  */
#define SIGSEGV  11 /* invalid memory reference            - terminate  */
#define SIGUSR2  12 /* application-defined 2               - terminate  */
#define SIGPIPE  13 /* write to a pipe with no reader      - terminate  */
#define SIGALRM  14 /* alarm clock                         - terminate  */
#define SIGTERM  15 /* software termination request        - terminate  */
#define SIGCHLD  17 /* child stopped or exited             - ignore     */
#define SIGCONT  18 /* continue a stopped process          - continue   */
#define SIGSTOP  19 /* stop: uncatchable, unblockable      - stop       */
#define SIGTSTP  20 /* terminal stop (^Z)                  - stop       */
#define SIGTTIN  21 /* background read from terminal       - stop       */
#define SIGTTOU  22 /* background write to terminal        - stop       */
#define SIGWINCH 28 /* terminal window size change         - ignore     */

/* Signal dispositions: a handler address, or one of these two sentinels. */
#define ECHOS_SIG_DFL ((uint64_t)0) /* default action for the signal   */
#define ECHOS_SIG_IGN ((uint64_t)1) /* ignore the signal entirely      */

/* sigprocmask() operations. */
#define ECHOS_SIG_BLOCK   0
#define ECHOS_SIG_UNBLOCK 1
#define ECHOS_SIG_SETMASK 2

/* Signals that cannot be caught, ignored or blocked. */
#define ECHOS_SIG_UNTRAPPABLE ((1u << (SIGKILL - 1)) | (1u << (SIGSTOP - 1)))

/* Every signal bit that exists. */
#define ECHOS_SIG_FULL_MASK 0xFFFFFFFFu

/*
 * SYS_SIGACTION argument. `handler` is ECHOS_SIG_DFL, ECHOS_SIG_IGN or the
 * address of a void(int) function in the program window. `restorer` is the
 * address the kernel returns to when the handler returns; it must point at a
 * function that issues SYS_SIGRETURN with rsp as its argument (the EchOS
 * runtime provides one), and it is required whenever a real handler is
 * installed. `mask` is blocked for the duration of the handler and restored
 * afterwards. `flags` is reserved and must be 0.
 */
struct echos_sigaction {
    uint64_t handler;
    uint64_t restorer;
    uint64_t mask;
    uint64_t flags;
};

/*
 * The frame the kernel builds on the user stack before entering a handler.
 * Its address is what the handler's return address points past, so the
 * restorer receives &context in rsp.
 *
 * The layout is part of the ABI: userland never writes it, it only hands the
 * pointer back through SYS_SIGRETURN, and the kernel validates `magic`, the
 * saved instruction pointer and the saved stack pointer before restoring
 * anything. `blocked` is the mask that applied while the handler ran;
 * `saved_mask` is what sigreturn restores.
 */
#define ECHOS_SIGFRAME_MAGIC 0x4543484F53494746ULL /* "ECHOSIGF" */

struct echos_sigcontext {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t rip, rsp, rflags;
    uint64_t signum;
    uint64_t blocked;
    uint64_t saved_mask;
    uint64_t magic;
};

/*
 * Bytes the kernel writes below the interrupted rsp to deliver a signal:
 *
 *   frame +  0   8 bytes of padding, so that frame + 8 is the handler's rsp
 *                and is 8 mod 16, the alignment a function entry expects
 *   frame +  8   the address of the runtime's restorer
 *   frame + 16   struct echos_sigcontext
 *
 * The handler is entered with rsp = frame + 8, so its `ret` pops the restorer
 * address from frame + 8 and leaves rsp at frame + 16 -- the address of the
 * context, which is what the restorer passes to SYS_SIGRETURN.
 */
#define ECHOS_SIGFRAME_BYTES \
    (16ULL + (uint64_t)sizeof(struct echos_sigcontext))
#define ECHOS_SIGFRAME_CONTEXT_OFFSET 16ULL

/*
 * SYS_SIGRETURN does not return to its caller in the usual sense: on success
 * the kernel rebuilds the saved user context and iretq's straight into it, so
 * the restorer's `ret` appears to have returned to the interrupted instruction.
 * A refused frame (bad magic, unmapped rip, rsp outside the stack) restores
 * nothing and returns -EINVAL to the restorer, which the runtime treats as
 * fatal: there is no safe state to continue a corrupted frame from.
 */

/* ------------------------------------------------------------------------- */
/* Terminal (Milestone 18)                                                   */
/* ------------------------------------------------------------------------- */

/* termios c_lflag bits. */
#define ECHOS_ICANON 0x00000002u /* canonical (line buffered) input        */
#define ECHOS_ECHO   0x00000008u /* echo typed characters                  */
#define ECHOS_ISIG   0x00000001u /* enable INTR/QUIT/SUSP characters       */
#define ECHOS_IEXTEN 0x00008000u /* enable the EOF character               */

/* termios c_iflag bits that are meaningful here. */
#define ECHOS_ICRNL  0x00000100u /* map CR to NL on input                  */

/* termios c_oflag bits. */
#define ECHOS_OPOST  0x00000001u /* implementation-defined output processing */

/* termios c_cc indexes. */
#define ECHOS_VINTR   0
#define ECHOS_VQUIT   1
#define ECHOS_VERASE  2
#define ECHOS_VKILL   3
#define ECHOS_VEOF    4
#define ECHOS_VSUSP   5
#define ECHOS_VSTART  6
#define ECHOS_VSTOP   7
#define ECHOS_NCCS    8

/* tcsetattr() actions. This implementation applies changes immediately and
 * drains nothing, so all three behave the same; they exist so a program can
 * say what it means. */
#define ECHOS_TCSANOW   0
#define ECHOS_TCSADRAIN 1
#define ECHOS_TCSAFLUSH 2

/*
 * The terminal settings structure. Fixed-size and versioned by its own size:
 * a caller passes this exact struct, never a longer or shorter one.
 */
struct echos_termios {
    uint32_t iflag;
    uint32_t oflag;
    uint32_t cflag;  /* unused: there is no baud rate or character size */
    uint32_t lflag;
    uint8_t cc[ECHOS_NCCS];
    uint8_t pad[4];
};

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
    ECHOS_PROC_STOPPED = 6, /* appended by Milestone 18; earlier values fixed */
};

/* ------------------------------------------------------------------------- */
/* Wait status (Milestone 18)                                                */
/* ------------------------------------------------------------------------- */

/*
 * EchOS keeps its Milestone 9 contract -- the wait status of a normally
 * exiting process *is* the exit code it passed to exit(), not the traditional
 * (code << 8) -- and encodes the other outcomes in a reserved high range so a
 * normal status can never be confused with them.
 *
 *   0x0000000000000000 .. 0x00FFFFFFFFFFFFFF  normal exit: the exit code
 *   0xFF00000000000000 | signal               killed by that signal
 *   0xFF00000000010000 | signal               stopped by that signal
 *   0xFF00000000020000 | signal               continued (the SIGCONT)
 *   0xFFFFFFFFFFFFFFFF                        killed by a CPU exception
 *
 * The tag occupies bits 56-63, which no real exit code reaches: SYS_EXIT takes
 * a uint64 and the shell, the tests and every runtime in the tree pass small
 * values. The helpers below are the only supported way to decode it.
 */
#define ECHOS_WSTATUS_TAG         0xFF00000000000000ULL
#define ECHOS_WSTATUS_SIGNALLED   0xFF00000000000000ULL
#define ECHOS_WSTATUS_STOPPED     0xFF00000000010000ULL
#define ECHOS_WSTATUS_CONTINUED   0xFF00000000020000ULL
#define ECHOS_WSTATUS_SIG_MASK    0x00000000000000FFULL

#define ECHOS_WEXITED(status) \
    (((status) & ECHOS_WSTATUS_TAG) == 0 && (status) != ~0ULL)
#define ECHOS_WEXITSTATUS(status) ((int)((status) & 0x000000000000FFFFULL))
#define ECHOS_WIFSIGNALED(status) \
    (((status) & ~ECHOS_WSTATUS_SIG_MASK) == ECHOS_WSTATUS_SIGNALLED)
#define ECHOS_WTERMSIG(status) ((int)((status) & ECHOS_WSTATUS_SIG_MASK))
#define ECHOS_WIFSTOPPED(status) \
    (((status) & ~ECHOS_WSTATUS_SIG_MASK) == ECHOS_WSTATUS_STOPPED)
#define ECHOS_WSTOPSIG(status) ((int)((status) & ECHOS_WSTATUS_SIG_MASK))
#define ECHOS_WIFCONTINUED(status) \
    (((status) & ~ECHOS_WSTATUS_SIG_MASK) == ECHOS_WSTATUS_CONTINUED)

/* waitpid()/SYS_WAIT option bits. */
#define ECHOS_WNOHANG    1 /* return 0 at once when nothing changed      */
#define ECHOS_WUNTRACED  2 /* also report stopped children               */
#define ECHOS_WCONTINUED 4 /* also report continued children             */

/* Maximum pending-signal depth per process is one bit per signal: a second
 * delivery of an already-pending signal is merged, exactly as POSIX allows. */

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

/* SYS_NETINFO: the live configuration and the stack's own counters.
 * Addresses are the numeric values the kernel uses (10.0.2.15 is 0x0A00020F),
 * not wire order: user programs format them, they never put them on a wire. */
#define ECHOS_NET_MAC_LEN 6
#define ECHOS_NIC_NONE 0
#define ECHOS_NIC_VIRTIO 1
#define ECHOS_NIC_E1000 2

struct echos_netinfo {
    uint32_t ip;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns;
    uint8_t mac[ECHOS_NET_MAC_LEN];
    uint8_t configured; /* a lease has been accepted          */
    uint8_t link_up;    /* the device reports carrier         */
    uint8_t device_up;  /* an Ethernet device was initialised */
    uint8_t driver;     /* ECHOS_NIC_* in the former padding byte */
    uint64_t rx_packets;
    uint64_t tx_packets;
    uint64_t tx_dropped;
    uint64_t arp_requests;
    uint64_t arp_cache_hits;
    uint64_t icmp_replies_received;
    uint64_t udp_received;
    uint64_t tcp_segments;
    uint64_t checksum_errors;
    uint64_t dhcp_offers;
    uint64_t dhcp_acks;
    uint64_t dns_answers;
};

/* SYS_NETPING: round-trip times are milliseconds, rounded down. */
struct echos_netping {
    uint32_t sent;
    uint32_t replies;
    uint32_t min_ms;
    uint32_t max_ms;
    uint32_t avg_ms;
    uint32_t padding;
};

/* ------------------------------------------------------------------------- */
/* User-space graphics (Milestone 20)                                        */
/* ------------------------------------------------------------------------- */

/*
 * The graphics architecture is user space; the kernel only moves memory and
 * events. These structures are what both sides agree on:
 *
 *   SYS_SCREENINFO  describes the framebuffer. A panel that is not 32-bit
 *                   direct colour is refused, because the compositor speaks
 *                   exactly one pixel format.
 *   SYS_SCREENMAP   maps it, for the graphics server only.
 *   SYS_SHMCREATE / SYS_SHM_ATTACH  share a pixel buffer between a client
 *                   and the server without copying it through a syscall.
 *   SYS_MSGSEND / SYS_MSGRECV  carry window requests and events between
 *                   processes; the kernel stamps the sender.
 *   SYS_INPUTPOLL   hands one PS/2 event to the graphics server.
 *   SYS_INPUTWAIT   blocks the graphics server until an event (or one of its
 *                   own messages) arrives, so its loop is input-driven and
 *                   not a poll on a timer. A timeout in ticks bounds the wait.
 */
#define ECHOS_SHM_NAME_MAX 32

/* Where SYS_SCREENMAP maps the framebuffer: one fixed address, far below
 * the mmap window and above the program image, so the server's pointer to
 * the screen is the same in every server process. */
#define ECHOS_SCREEN_BASE 0x00000F0000000000ULL

struct echos_screeninfo {
    uint32_t width;
    uint32_t height;
    uint32_t stride;  /* pixels per row, may be wider than width */
    uint32_t bpp;     /* must be 32                               */
    uint64_t size;    /* mapped bytes of the framebuffer          */
};

/* Input event kinds handed to the graphics server. The server turns raw
 * scancodes and movements into window events; the kernel never does. */
#define ECHOS_INPUT_KEY    1
#define ECHOS_INPUT_MOVE   2
#define ECHOS_INPUT_BUTTON 3
#define ECHOS_INPUT_WHEEL  4

struct echos_input_event {
    uint32_t kind;      /* ECHOS_INPUT_*                          */
    uint32_t code;      /* scancode for a key                      */
    int32_t dx;         /* movement, positive right/up              */
    int32_t dy;
    uint32_t modifiers; /* PS/2 modifier bits, buttons for a mouse  */
    uint32_t pressed;   /* 1 for a press, 0 for a release          */
    uint64_t tick;      /* PIT tick the kernel queued it on        */
    char character[8];  /* printable ASCII, or empty                */
};

/* Largest payload of one message, and its queue slot in the kernel. */
#define ECHOS_MSG_DATA 1000

struct echos_msg {
    uint32_t from;   /* the kernel's answer, never the payload's claim */
    uint32_t length; /* bytes used in data                            */
    uint8_t data[ECHOS_MSG_DATA];
};

/* Kernel notification to the graphics server: a process it was talking to
 * has exited, so its windows must go. `from` is 0 for a kernel message. */
#define ECHOS_GFX_MSG_EXIT 0x80

/* Window protocol messages. The graphics server owns the meaning of every
 * field; the kernel copies the bytes without interpreting them. */
#define ECHOS_GFX_HELLO      1 /* client -> server: who am I             */
#define ECHOS_GFX_HELLO_ACK  2 /* server -> client: welcome              */
#define ECHOS_GFX_CREATE     3 /* client -> server: new window           */
#define ECHOS_GFX_CREATED    4 /* server -> client: id, shm id, size     */
#define ECHOS_GFX_DESTROY    5 /* client -> server: close my window      */
#define ECHOS_GFX_PRESENT    6 /* client -> server: my buffer is ready   */
#define ECHOS_GFX_CONFIGURE  7 /* client -> server: move and/or resize   */
#define ECHOS_GFX_TITLE      8 /* client -> server: new title            */
#define ECHOS_GFX_EVENT      9 /* server -> client: an event happened    */
#define ECHOS_GFX_RAISE     10 /* client -> server: bring me to the top  */
#define ECHOS_GFX_PING      11 /* client -> server: are you there?       */
#define ECHOS_GFX_ACTIVATE  12 /* desktop -> server: raise pid x's window */
#define ECHOS_GFX_VISIBLE   13 /* client -> server: show or hide in flags */
#define ECHOS_GFX_ACTIVE    14 /* server -> desktop: the focused app changed  */
#define ECHOS_GFX_ACTION    15 /* desktop -> server: minimise/zoom/close app  */

/* PRESENT flags. Clients without a theme request keep a dark frame. */
#define ECHOS_GFX_PRESENT_LIGHT 1u
/* Bits 8..15 carry the corner radius of an undecorated shell panel. */
#define ECHOS_GFX_PRESENT_RADIUS_SHIFT 8u

/* Event kinds in an ECHOS_GFX_EVENT message (field `flags`). */
#define ECHOS_GFX_EV_KEY     1
#define ECHOS_GFX_EV_MOVE    2
#define ECHOS_GFX_EV_BUTTON  3
#define ECHOS_GFX_EV_WHEEL   4
#define ECHOS_GFX_EV_FOCUS   5
#define ECHOS_GFX_EV_BLUR    6
#define ECHOS_GFX_EV_CLOSE   7

/* One window protocol message. The fields are generic integers: the server
 * gives each message type its own meaning, exactly as a protocol struct
 * should, and no pointer ever crosses the boundary. */
struct echos_gfx_msg {
    uint32_t type;    /* ECHOS_GFX_*                                  */
    uint32_t window;  /* window id, 0 when not yet assigned          */
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    uint32_t key;     /* scancode or button mask                     */
    uint32_t mods;
    uint32_t shm_id;
    uint32_t shm_bytes;
    uint32_t flags;   /* event kind, pressed state                   */
    uint32_t character;
    char title[48];
};

/* Longest hostname SYS_NETDNS accepts, including the terminating NUL. */
#define ECHOS_NETDNS_NAME_MAX 254
/* Largest payload SYS_NETUDP exchanges, including the echoed reply. */
#define ECHOS_NETUDP_MAX 512

/* Plain HTTP/1.0, one bounded GET per call. */
#define ECHOS_HTTP_LIMIT 32768
enum { TCP_OPEN, TCP_SEND, TCP_RECV, TCP_CLOSE };
enum { POLL_WINDOW = 1, POLL_TCP = 2, POLL_PIPE = 4 };
struct echos_http_request {
    uint32_t ip;
    char host[254];
    char path[512];
};

#endif /* ECHOS_ABI_H */
