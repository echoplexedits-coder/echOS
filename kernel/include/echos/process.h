/* EchOS — native user processes (Milestone 9) */
#ifndef ECHOS_PROCESS_H
#define ECHOS_PROCESS_H

#include <echos/types.h>
#include <echos/elf.h>
#include <echos/fd.h>
#include <echos/vma.h>

/*
 * A process is a program image plus everything it owns: one address space, one
 * user stack, one descriptor table, one thread. Threads are the scheduler's
 * unit of execution and hold only a kernel stack; the address space belongs to
 * the process, which is why process_release() -- the thread's reap hook, run
 * after the CPU has left both the thread's stack and its address space -- is
 * the only place a space is destroyed.
 *
 * Milestone 9 adds the parts that make this a lifecycle rather than a single
 * launch: fork() copies a running image into a second address space, exec()
 * replaces an image without changing the process identity, wait() collects a
 * child's exit status, and every process knows its parent and children.
 *
 * Life cycle (see process_set_state() for the exact legal edges):
 *
 *   CREATED --start--> READY --scheduled--> RUNNING
 *                                        |  ^    |
 *                         block (wait,  |  |    | stop (SIGSTOP/SIGTSTP/
 *                         sleep, pipe,  v  |    | SIGTTIN/SIGTTOU)
 *                         console)    BLOCKED  v
 *                                        |   STOPPED --SIGCONT--> RUNNING
 *                         exit or fault  |
 *                         or a fatal     |
 *                         signal         v
 *                                     ZOMBIE --collected--> REAPED
 *
 * A stopped process is not finished: it keeps its pid, space, descriptors and
 * kernel stack, and its thread is parked on the slot's own signal channel until
 * SIGCONT (or a fatal signal, which lets it die from that boundary).
 *
 * Kernel-created processes (the boot demos) have no parent: their ZOMBIE step
 * is skipped and reaping releases the slot immediately, exactly as in
 * Milestone 8. A process with a parent stays a ZOMBIE, holding only its slot
 * and exit status, until the parent collects it. Orphans -- children whose
 * parent exited first -- are reparented to the kernel and released on exit.
 *
 * Address-space layout (see <echos/abi.h> for the numbers):
 *
 *   0x0000000000400000 .. 0x0000000040000000  program window (ELF_LOAD_*)
 *   0x00007FFFFFFF0000 .. 0x00007FFFFFFFF000  user stack, 16 KiB
 *   ...                                      empty; one unmapped guard page
 *                                            directly below the stack
 */

#define PROCESS_MAX 32
#define GNU_STACK_SIZE (512ULL * 1024)
#define GNU_USER_ID 1000u
#define PROCESS_NAME_MAX 32
#define PROCESS_ARG_MAX 8
#define PROCESS_ENV_MAX 8
#define PROCESS_STRING_MAX 96

/* Exit status used when the process was killed instead of exiting. */
#define PROCESS_STATUS_FAULTED 0xFFFFFFFFFFFFFFFFULL

/* No parent: the kernel (boot demos) or an orphan reparented to it. */
#define PROCESS_NO_PARENT 0xFF

enum process_state {
    PROCESS_CREATED = 0, /* image built, thread not created yet            */
    PROCESS_READY,       /* runnable                                       */
    PROCESS_RUNNING,     /* the thread is executing (or inside a syscall)  */
    PROCESS_BLOCKED,     /* waiting for a child, a pipe or console input   */
    PROCESS_ZOMBIE,      /* exited, resources freed, status not collected  */
    PROCESS_REAPED,      /* slot free (only state used by a free slot)     */
    /*
     * Milestone 18: stopped by a job-control signal (SIGSTOP, SIGTSTP,
     * SIGTTIN, SIGTTOU). The thread is parked on the slot's signal channel,
     * keeps its address space and descriptors, and resumes as RUNNING when
     * SIGCONT arrives. A stopped process is *not* finished and has no exit
     * status yet.
     */
    PROCESS_STOPPED = 6,
};

struct process;
struct thread;

/* Everything a fork needs from the caller's interrupt frame. */
struct user_regs {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp, rsp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rip, rflags;
};

/* Experimental x86-64 glibc runtime. */
#define PROCESS_WORKERS 4
const char *process_exec_path(const struct process *process);
uint64_t process_brk(struct process *process, uint64_t requested);
bool process_group_exiting(const struct process *p);
int64_t process_clone_worker(struct process *p, const struct user_regs *regs,
                             uint64_t tls, uint32_t *parent_tid, uint64_t clear_tid);
void process_thread_leaving(struct process *p, struct thread *self);
uint64_t process_stack_size(const struct process *p);
bool process_has_workers(struct process *p);
uint32_t process_tid(struct process *p);
unsigned process_futex_wake(struct process *p, uint64_t addr, unsigned count);

/* What to run, and with which initial stack contents. */
struct process_spec {
    const char *path;        /* VFS path of a static ELF64 executable */
    const char *name;        /* short name for logs (truncated if longer) */
    const char *const *argv; /* argv[0..argc), argv[0] conventionally the path */
    uint32_t argc;
    const char *const *envp; /* may be NULL: the default environment is used */
    uint32_t envc;
};

/* Why process_create() failed. */
enum process_error {
    PROCESS_OK = 0,
    PROCESS_ERR_ARGUMENT,  /* bad spec: null path, argc 0, too many args, ... */
    PROCESS_ERR_NOT_FOUND, /* the path does not resolve */
    PROCESS_ERR_NOT_FILE,  /* the path is a directory */
    PROCESS_ERR_ELF,       /* the file is not a loadable ELF (see *elf) */
    PROCESS_ERR_STACK,     /* argv/envp do not fit in the stack headroom */
    PROCESS_ERR_MEMORY,    /* no frame, page table or thread could be made */
    PROCESS_ERR_NO_SLOT,   /* PROCESS_MAX processes already live */
};

/* What the shell's ps command needs; no kernel addresses are exposed. */
struct process_info {
    uint32_t pid;
    uint32_t ppid;      /* 0 for a kernel-created process or an orphan */
    uint32_t state;     /* enum process_state */
    uint32_t pad;
    char name[PROCESS_NAME_MAX];
    uint64_t exit_status;
    uint64_t ticks;     /* timer ticks since the process was started */
};

/*
 * Load `spec->path` through the VFS, build an address space from its PT_LOAD
 * segments, build the initial stack, and return the process (not yet running).
 * The process has no parent: it is the kernel's. On failure the partially
 * built address space is destroyed and NULL is returned; `*error` says what
 * went wrong and, for PROCESS_ERR_ELF, `*elf` carries the loader's verdict.
 * Both out parameters are optional.
 */
struct process *process_create(const struct process_spec *spec,
                               enum process_error *error,
                               enum elf_status *elf);

/* Create the thread and enter ring 3 on it. */
bool process_start(struct process *process);

/*
 * Fork the calling process. Writable pages are shared copy-on-write: both
 * spaces map them read-only, the first store on either side takes a private
 * copy, and untouched lazy pages stay untouched in both. Read-only pages are
 * shared. The child also gets a copy of the descriptor table and the area
 * list, and a thread that returns from the same instruction with rax = 0. The
 * parent's rax becomes the child's pid. Returns the child pid, or a negative
 * -errno with nothing left behind.
 *
 * `regs` is the parent's user state at the syscall boundary.
 */
int64_t process_fork(struct process *parent, const struct user_regs *regs);

/*
 * Replace `process`'s image with `path`, preserving its pid and descriptor
 * table. Transactional: the new space and stack are fully built before
 * anything is committed, so a failure returns false and the caller keeps
 * running its old image. On success this never returns -- it enters the new
 * program in ring 3.
 */
bool process_exec(struct process *process, const char *path,
                  const char *const *argv, uint32_t argc,
                  enum process_error *error, enum elf_status *elf);

/*
 * Wait for one of `parent`'s children to change state. `want_pid` > 0 names a
 * child; `want_pid` == -1 any child; `want_pid` < -1 any child in process
 * group -want_pid. Blocks on the scheduler's wait list; never busy-waits.
 *
 * `options` is ECHOS_WNOHANG (return 0 instead of blocking when nothing has
 * changed), ECHOS_WUNTRACED (also report a child that stopped) and
 * ECHOS_WCONTINUED (also report one that continued). Returns the child's pid
 * with the status encoding from <echos/abi.h> in `*status`, or a negative
 * -errno (-ECHILD when there is no such child, -EINTR when a deliverable
 * signal interrupted the wait).
 */
int64_t process_wait(struct process *parent, int64_t want_pid,
                     uint32_t options, uint64_t *status);

/* Exit-status helpers for the shell's "status 0x..." line. */
const char *process_state_name(enum process_state state);

/* The process owning the calling thread, or NULL for a kernel thread. */
struct process *process_current(void);

/*
 * Record a normal exit status. Called by SYS_EXIT and by the exception
 * handler; the process slot stays live until the thread is reaped and
 * process_release() runs. Children are reparented here.
 */
void process_exit(struct process *process, uint64_t status);

/* Record that `process` died of a CPU exception, so the log can say which. */
void process_note_fault(struct process *process, uint64_t vector);

/* Scheduler-facing state helpers (see the diagram above). */
void process_mark_running(struct process *process);
void process_mark_blocked(struct process *process);
void process_mark_ready(struct process *process);

/* Wake a process blocked in wait() on a child state change. */
void process_wake_parent(struct process *process);

uint32_t process_pid(const struct process *process);
uint32_t process_ppid(const struct process *process);
enum process_state process_state(const struct process *process);
uint64_t process_space(const struct process *process);
const char *process_name(const struct process *process);

/* The ELF entry point the process will be entered at. */
uint64_t process_entry_point(const struct process *process);

/*
 * The rsp the process will be entered with. Every process has the same value
 * here -- the stack layout is identical -- and the isolation test uses that:
 * one virtual address, one physical frame per process.
 */
uint64_t process_stack_pointer(const struct process *process);

/* True until the slot is released (a zombie is still live). */
bool process_live(const struct process *process);

/* True once the process called exit or was killed; status is then final. */
bool process_finished(const struct process *process);
uint64_t process_exit_status(const struct process *process);

/* The descriptor table of a live process (never freed under its owner). */
struct fd_table *process_fd_table(struct process *process);

/* Per-process syscall bounce buffer (SYS_IO_MAX bytes), never NULL. */
uint8_t *process_io_buffer(struct process *process);

/* Timer ticks since the process was started; 0 when it has not started. */
uint64_t process_elapsed_ticks(const struct process *process);

/* Processes created since boot, including finished ones. */
uint64_t process_count(void);

/* Slots currently live (created and not yet released), zombies included. */
uint64_t process_live_count(void);

/* Processes killed by a CPU exception since boot. */
uint64_t process_kill_count(void);

/* Processes in each state right now, for the boot test's leak report. */
uint64_t process_state_count(enum process_state state);

/* The `index`-th live process (creation-slot order), for SYS_GETINFO. */
bool process_info_get(uint32_t index, struct process_info *out);

/* Joinable children of `parent` still alive or uncollected. */
uint32_t process_child_count(const struct process *parent);

/* ---- anonymous memory, demand paging and copy-on-write (Milestone 11) --- */

/*
 * Try to resolve a user page fault inside `process`. Returns true when the
 * fault was a normal event -- a copy-on-write store or the first touch of a
 * lazy anonymous page -- and the faulting instruction can be retried.
 * Returns false for anything the process must not do, or when the frame for a
 * legitimate fault could not be allocated; the caller then kills the process.
 */
bool process_handle_fault(struct process *process, uint64_t error,
                          uint64_t address);

/*
 * Create an anonymous lazy mapping of `length` bytes (rounded up to pages).
 * `hint` 0 lets the kernel choose from the process's mmap window; a non-zero
 * hint must be free exactly as asked. On success `*address_out` is the base
 * and 0 is returned; otherwise a negative -errno.
 */
int64_t process_map_anon(struct process *process, uint64_t hint,
                         uint64_t length, uint64_t prot,
                         uint64_t *address_out);

/*
 * Map `page_count` already allocated frames at a free address at or above
 * `hint` (0 means the process's mmap hint), with `prot` (VMM_* bits; the user
 * bit and non-executable are added here). Used by shared memory, whose frames
 * belong to the object, not to this process: the caller retains each frame
 * before mapping it, so the mapping and the object each hold a reference.
 * Returns 0 with *address_out set, or a negative -errno with nothing mapped.
 */
int64_t process_map_frames(struct process *process, uint64_t hint,
                           const uint64_t *frames, uint64_t page_count,
                           uint64_t prot, uint64_t *address_out);

/* Release [address, address+length): unmap the anonymous pages that exist and
 * shrink or split the areas that cover them. */
int64_t process_unmap(struct process *process, uint64_t address,
                      uint64_t length);

/* Change the permissions of a whole existing anonymous area. */
int64_t process_protect(struct process *process, uint64_t address,
                        uint64_t length, uint64_t prot);

/* The process's area list, for the mmap-family syscalls and diagnostics. */
struct vma_space *process_vma_space(struct process *process);
uint64_t process_mmap_hint(const struct process *process);
void process_set_mmap_hint(struct process *process, uint64_t hint);

/* Copy-on-write pages privatised, and lazy pages created, since boot. */
uint64_t process_cow_fault_count(void);
uint64_t process_demand_page_count(void);

/* ---- process groups, sessions and scheduling class (Milestone 11) ------- */

/* The process's group id: its pid until it moves itself or is moved. */
uint32_t process_pgid(const struct process *process);

/*
 * setpgid(pid, pgid): move `pid` (0 meaning the caller, which may also name a
 * direct child) into group `pgid` (0 meaning the target's own pid). The target
 * group must already exist in the target's own session: a group is the set of
 * live processes carrying that id, so creating one out of thin air would
 * create a group nobody can signal and nobody can own.
 * Returns 0 or a negative -errno (ESRCH, EPERM, EINVAL).
 */
int64_t process_setpgid(struct process *caller, int64_t pid, int64_t pgid);

/* The process's session id (also its pid until it calls setsid()). */
uint32_t process_sid(const struct process *process);

/*
 * setsid(): make the caller a session leader with no controlling terminal.
 * Its group becomes its own pid. Refused with -EPERM when the caller already
 * leads a process group *and* is not already alone in it; that is the POSIX
 * rule that stops a process from silently detaching a live group. Returns the
 * new session id or -errno.
 */
int64_t process_setsid(struct process *process);

/* getsid(pid): the session of `pid` (0 means the caller), or -errno. */
int64_t process_getsid(struct process *caller, int64_t pid);

/*
 * Live process with this pid, or NULL. Never returns a reaped slot; a zombie
 * is still returned because it still exists as a status to be collected.
 */
struct process *process_find(uint32_t pid);

/* The next live process after index `from` (0 to start), for group scans. */
struct process *process_next_live(uint32_t from, uint32_t *next_index);

/* The kernel thread executing for `process`, or NULL when it has none. */
struct thread *process_thread(const struct process *process);

/*
 * The signal-facing transitions, called only from kernel/proc/signal.c at a
 * return-to-user boundary.
 *
 * process_stop() parks the calling thread (it must be the process's own
 * thread), records the stopping signal and tells the parent. It returns when
 * SIGCONT resumes the process. process_continue() is the other side and is
 * safe to call from any context: it is what SIGCONT's default action does, and
 * what an orphaned stopped child gets when its parent goes away.
 */
void process_stop(struct process *process, int signum);
void process_continue(struct process *process);

/* Record that `process` was terminated by `signum` (exit status + counters). */
void process_note_signal(struct process *process, int signum);

/* Has the process a stop it has not yet reported to its parent? */
bool process_stop_unreported(const struct process *process);
bool process_continue_unreported(const struct process *process);

/* Signal state accessors used by the delivery path and the syscall layer. */
uint32_t process_pending(const struct process *process);
void process_set_pending(struct process *process, uint32_t set);
void process_add_pending(struct process *process, int signum);
uint32_t process_signal_blocked(const struct process *process);
void process_set_signal_blocked(struct process *process, uint32_t set);
uint64_t process_signal_handler(const struct process *process, int signum);
bool process_signal_handler_set(struct process *process, int signum,
                                uint64_t handler, uint64_t mask);
uint64_t process_signal_handler_mask(const struct process *process,
                                    int signum);
uint64_t process_signal_restorer(const struct process *process);
void process_set_signal_restorer(struct process *process, uint64_t restorer);

/* Signals delivered to a live process since boot (diagnostics). */
uint64_t process_signals_delivered(void);

/* Scheduling priority of the process's thread (THREAD_PRIORITY_DEFAULT
 * before it starts). */
int process_priority(const struct process *process);
void process_set_priority(struct process *process, int priority);

#endif /* ECHOS_PROCESS_H */
