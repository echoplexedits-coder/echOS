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
 *                                        |  ^
 *                         block (wait,  |  | wake
 *                         sleep, pipe,  v  |
 *                         console)    BLOCKED
 *                                        |
 *                         exit or fault  |
 *                                        v
 *                                     ZOMBIE --collected--> REAPED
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
};

struct process;

/* Everything a fork needs from the caller's interrupt frame. */
struct user_regs {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp, rsp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rip, rflags;
};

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
 * Wait for one of `parent`'s children to become a zombie. `want_pid` < 0 waits
 * for any child. Blocks on the scheduler's wait list; never busy-waits.
 * Returns the collected child's pid with its status in `*status`, or a
 * negative -errno (-ECHILD when there is no such child).
 */
int64_t process_wait(struct process *parent, int64_t want_pid,
                     uint64_t *status);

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
 * group must already exist: a group is the set of live processes carrying that
 * id, so creating one out of thin air would create a group nobody can signal.
 * Returns 0 or a negative -errno (ESRCH, EPERM, EINVAL).
 */
int64_t process_setpgid(struct process *caller, int64_t pid, int64_t pgid);

/* Scheduling priority of the process's thread (THREAD_PRIORITY_DEFAULT
 * before it starts). */
int process_priority(const struct process *process);
void process_set_priority(struct process *process, int priority);

#endif /* ECHOS_PROCESS_H */
