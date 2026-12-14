/*
 * EchOS — the process slot, visible to the kernel's process-control code.
 *
 * <echos/process.h> is the public face of the process table: everything the
 * rest of the kernel needs is a function there. Signal delivery, however, is
 * inseparable from the slot itself (it reads and writes the pending set, the
 * mask, the dispositions and the stop/continue reporting flags in one
 * interrupt-disabled step), so the definition lives here and only
 * kernel/proc/process.c and kernel/proc/signal.c include it.
 *
 * Nothing in this header is part of the syscall ABI. The user-visible copy of
 * a process is struct echos_procinfo in <echos/abi.h>.
 */
#ifndef ECHOS_PROCESS_INTERNAL_H
#define ECHOS_PROCESS_INTERNAL_H

#include <echos/types.h>
#include <echos/process.h>
#include <echos/fd.h>
#include <echos/vma.h>
#include <echos/abi.h>

struct process {
    uint32_t pid;        /* 0 means the slot has never been used       */
    uint32_t parent;     /* slot index, or PROCESS_NO_PARENT           */
    uint32_t children;   /* bitmask over slot indices                  */
    enum process_state state;
    bool started;
    char name[PROCESS_NAME_MAX];
    uint64_t space;
    uint64_t entry;       /* ELF entry point, verified mapped at creation */
    uint64_t initial_rsp; /* user stack pointer, verified mapped          */
    uint64_t start_tick;
    uint64_t exit_status;
    uint64_t fault_vector;
    uint32_t pgid;   /* process group: its pid until it is moved  */
    uint32_t sid;    /* session id: also its pid at creation      */
    int priority;    /* scheduling class handed to its thread     */
    struct thread *thread;
    bool gnu, group_exiting;
    unsigned worker_refs;
    struct thread *workers[PROCESS_WORKERS];
    struct user_regs worker_regs[PROCESS_WORKERS];
    struct fd_table fds;
    /*
     * Set for a fork() child: its thread resumes the parent's user state
     * instead of starting at `entry`. `fork_regs.rax` is 0 there.
     */
    bool forked;
    struct user_regs fork_regs;
    /*
     * Anonymous mappings and the address the next mmap looks at first. The
     * area list is metadata the page tables cannot provide: it distinguishes a
     * lazy page that has not been touched yet from an address that was never
     * valid, which is the difference between resolving a fault and killing the
     * process.
     */
    struct vma_space vmas;
    uint64_t mmap_hint;
    uint64_t brk;
    char exec_path[SYS_PATH_MAX];
    /*
     * Bounce buffer for SYS_READ/SYS_WRITE. Per process, not global: a pipe or
     * console read may block, and while it is blocked another process must not
     * be able to overwrite the bytes on their way to a user buffer.
     */
    uint8_t io_buffer[SYS_IO_MAX];

    /* ---- signals (Milestone 18) ---------------------------------------- */

    /*
     * One bit per signal. `pending` is what has been generated but not yet
     * delivered; `blocked` is the signal mask; a second generation of an
     * already-pending signal is merged (one bit cannot hold two).
     *
     * Dispositions are a handler address or ECHOS_SIG_DFL / ECHOS_SIG_IGN;
     * handler_mask[i] is blocked while signal i's handler runs. The restorer
     * is the single trampoline the runtime installs for every handler: it
     * receives the context address in rsp after the handler returns.
     */
    uint32_t sig_pending;
    uint32_t sig_blocked;
    uint64_t sig_handler[ECHOS_NSIG];
    uint64_t sig_handler_mask[ECHOS_NSIG];
    uint64_t sig_restorer;

    /*
     * Stop/continue bookkeeping. `stop_signal` is the signal that stopped the
     * process (0 when it is not stopped), and the two `..._reported` flags say
     * whether the parent has already been told, so waitpid() reports each
     * transition exactly once. `sig_channel` is the wait channel a stopped
     * thread parks on; it is a field address, so it is stable and non-zero.
     */
    uint32_t stop_signal;
    bool stop_pending;   /* a stop the parent has not been told about yet */
    bool continue_pending; /* a continue the parent has not been told about */
    uint64_t sig_channel;

    /* Deliveries and generations, for diagnostics and the boot report. */
    uint64_t signals_delivered;
};

extern struct process processes[PROCESS_MAX];

static inline uint32_t process_slot(const struct process *process) {
    return (uint32_t)(process - processes);
}

/* Is `mask` a valid signal set (no bit outside ECHOS_NSIG)? */
static inline bool process_signal_mask_ok(uint32_t mask) {
    return (mask & ~(uint32_t)ECHOS_SIG_FULL_MASK) == 0;
}

#endif /* ECHOS_PROCESS_INTERNAL_H */
