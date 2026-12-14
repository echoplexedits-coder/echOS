/*
 * EchOS — signal generation, delivery and default actions (Milestone 18).
 *
 * The whole design rests on one rule: a signal is *recorded* where it is
 * generated and *delivered* only at a return-to-user boundary. Generation
 * happens in ring 0, often inside another process's syscall (kill) or inside
 * the terminal input path (^C); delivery happens in signal_deliver_pending(),
 * called from syscall_dispatch() and from interrupt_dispatch() just before the
 * kernel would iretq back into ring 3.
 *
 * That split is what makes the subsystem safe:
 *
 *   - nothing here runs inside an interrupt handler, so no handler ever has to
 *     cope with a half-updated frame;
 *   - the scheduler is not involved in delivery at all: the process's own
 *     thread rewrites its own user context;
 *   - a signal that terminates calls thread_exit(), the same path a normal
 *     exit uses, so stack reclamation, address-space destruction and parent
 *     notification happen exactly once, in exactly one place.
 *
 * Handler frames are built with the kernel's validated copy-out helper, which
 * resolves copy-on-write and lazy stack pages the way a user-mode store would
 * have. The handler address, the restorer address, the saved rip and the saved
 * rsp are all checked before anything is written, and SYS_SIGRETURN checks them
 * again before restoring, so neither a wild handler nor a forged frame can put
 * the CPU anywhere the process could not already jump.
 */

#include <echos/signal.h>
#include <echos/process.h>
#include <echos/scheduler.h>
#include <echos/thread.h>
#include <echos/vmm.h>
#include <echos/irq.h>
#include <echos/syscall.h>
#include <echos/abi.h>
#include <echos/kprintf.h>
#include <echos/panic.h>
#include <echos/types.h>

#include "../proc/process_internal.h"

/*
 * The only rflags bits a signal frame can put back into the CPU. Everything
 * else -- IOPL, NT, VM, RF, AC as a privilege lever -- is stripped, so a
 * crafted frame cannot return to ring 0 or restore a state the kernel does not
 * hand out.
 */
#define SIGRETURN_RFLAGS_ALLOWED \
    ((uint64_t)0x00200AD5ULL) /* CF PF AF ZF SF TF DF OF AC ID */

static uint64_t generated_total;
static uint64_t delivered_total;
static uint64_t terminated_total;
static uint64_t stopped_total;

static const char *const signal_names[ECHOS_NSIG] = {
    "none",    "SIGHUP",  "SIGINT",  "SIGQUIT", "SIGILL",  "SIGTRAP",
    "SIGABRT", "SIGBUS",  "SIGFPE",  "SIGKILL", "SIGUSR1", "SIGSEGV",
    "SIGUSR2", "SIGPIPE", "SIGALRM", "SIGTERM", /* 16 unused */ "SIGCHLD",
    "SIGCONT", "SIGSTOP", "SIGTSTP", "SIGTTIN", "SIGTTOU", /* 23-27 */ "none",
    "none",    "none",    "none",    "none",    "SIGWINCH", "none",
    "none",    "none",
};

bool signal_valid(int64_t signum) {
    return signum > 0 && signum < ECHOS_NSIG;
}

const char *signal_name(int signum) {
    if (signum <= 0 || signum >= ECHOS_NSIG) {
        return "none";
    }
    return signal_names[signum];
}

bool signal_default_ignores(int signum) {
    /* SIGCHLD and SIGWINCH are informational; ignoring them loses nothing. */
    return signum == SIGCHLD || signum == SIGWINCH;
}

bool signal_default_stops(int signum) {
    return signum == SIGSTOP || signum == SIGTSTP || signum == SIGTTIN ||
           signum == SIGTTOU;
}

/* ------------------------------------------------------------------------- */
/* Permission model                                                          */
/* ------------------------------------------------------------------------- */

/*
 * EchOS has no user ids yet, so "may this process signal that one" cannot be
 * answered as root-versus-user. The conservative rule used here is the one the
 * job-control design needs and nothing more:
 *
 *   - a process may always signal itself;
 *   - any two processes in the same session may signal each other, because a
 *     session is the unit a terminal and its jobs share;
 *   - the kernel (sender == NULL) may signal anything: terminal characters and
 *     resource-limit enforcement are not attributable to a user process.
 *
 * Everything else is -EPERM. A process therefore cannot reach into another
 * session, which is what stops one terminal's shell from disturbing another's.
 *
 * Being the target's parent is deliberately *not* enough on its own. An earlier
 * version allowed it, so a child that called setsid() could still be signalled
 * by the parent that started it -- which defeats the point of the session
 * boundary entirely, and made SIGTEST's cross-session case fail. A shell still
 * reaches its jobs because they are in the shell's session, not because they
 * are its children; this file has no user IDs, so a same-session check is the
 * only isolation the system actually has.
 */
static bool may_signal(const struct process *sender,
                       const struct process *target) {
    if (sender == NULL) {
        return true;
    }
    if (sender == target) {
        return true;
    }
    if (sender->sid != 0 && sender->sid == target->sid) {
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* Generation                                                                */
/* ------------------------------------------------------------------------- */

/*
 * Record one signal on one process.
 *
 * The pending bit is the whole record: a second generation of a signal that is
 * already pending merges, which is what POSIX permits and what keeps the state
 * a fixed 32 bits -- there is no allocation here to fail, so generation cannot
 * fail halfway through.
 *
 * Two signals need action at generation time rather than at delivery:
 *
 *   SIGCONT  a stopped thread is parked and will never reach a boundary by
 *            itself, so the continue happens here and the signal stays pending
 *            only so a parent waiting with WCONTINUED sees it.
 *   SIGKILL  same problem: waking the stopped process lets it reach the
 *            boundary where the kill is delivered.
 */
int64_t signal_send_process(struct process *sender, struct process *target,
                            int64_t signum) {
    if (target == NULL || target->pid == 0 || target->state == PROCESS_REAPED) {
        return -ECHOS_ESRCH;
    }
    if (!signal_valid(signum)) {
        return -ECHOS_EINVAL;
    }
    if (!may_signal(sender, target)) {
        return -ECHOS_EPERM;
    }
    if (signum == 0) {
        return 0; /* existence (and permission) probe only */
    }
    if (target->state == PROCESS_ZOMBIE) {
        return 0; /* nothing left to receive it; not an error */
    }

    uint64_t flags = irq_save_disable();
    target->sig_pending |= 1u << ((uint32_t)signum - 1);
    generated_total++;
    irq_restore(flags);

    if (target->state == PROCESS_STOPPED &&
        (signum == SIGCONT || signum == SIGKILL)) {
        process_continue(target);
    }

    /*
     * A process blocked on a pipe, the console or a child is not going to
     * return to ring 3 on its own. Waking it makes the blocking syscall return
     * -EINTR, which is the boundary where the signal is taken. A process that
     * is already runnable needs nothing.
     */
    struct thread *thread = process_thread(target);
    if (thread != NULL) {
        scheduler_interrupt_thread(thread);
    }
    return 0;
}

uint32_t signal_send_group(struct process *sender, uint32_t pgid,
                           int64_t signum) {
    if (pgid == 0) {
        return 0;
    }
    uint32_t sent = 0;
    uint32_t index = 0;
    struct process *target = NULL;
    while ((target = process_next_live(index, &index)) != NULL) {
        if (target->pgid != pgid) {
            continue;
        }
        if (signal_send_process(sender, target, signum) == 0) {
            sent++;
        }
    }
    return sent;
}

int64_t signal_send(struct process *sender, int64_t pid, int64_t signum) {
    if (!signal_valid(signum) && signum != 0) {
        return -ECHOS_EINVAL;
    }
    if (sender == NULL && pid <= 0) {
        return -ECHOS_EINVAL; /* no "current group" for the kernel itself */
    }

    if (pid > 0) {
        struct process *target = process_find((uint32_t)pid);
        if (target == NULL) {
            return -ECHOS_ESRCH;
        }
        return signal_send_process(sender, target, signum);
    }

    /* pid == -1: every process in the caller's session. */
    if (pid == -1) {
        uint32_t sent = 0;
        uint32_t index = 0;
        struct process *target = NULL;
        while ((target = process_next_live(index, &index)) != NULL) {
            if (sender != NULL && target->sid != sender->sid) {
                continue;
            }
            if (signal_send_process(sender, target, signum) == 0) {
                sent++;
            }
        }
        return (int64_t)sent;
    }

    /* pid < -1: the process group -pid. */
    if (-pid > (int64_t)UINT32_MAX) {
        return -ECHOS_EINVAL;
    }
    uint32_t group = (uint32_t)(-pid);
    uint32_t sent = signal_send_group(sender, group, signum);
    if (sent == 0 && signum != 0) {
        /* A group with no live member is indistinguishable from no group. */
        return signal_send_process(sender, process_find(group), signum);
    }
    return (int64_t)sent;
}

/* ------------------------------------------------------------------------- */
/* Delivery                                                                  */
/* ------------------------------------------------------------------------- */

/* Is `address` a mapped user address the process may execute from? */
static bool user_address_executable(uint64_t space, uint64_t address) {
    if (space == 0) {
        return false;
    }
    if (address < ELF_LOAD_MIN || address >= ELF_LOAD_MAX) {
        return false;
    }
    return vmm_space_translate(space, address) != 0;
}

bool signal_handler_address_ok(const struct process *process,
                               uint64_t address) {
    if (process == NULL) {
        return false;
    }
    return user_address_executable(process->space, address);
}

/*
 * Build the handler frame on the user stack and rewrite the return-to-user
 * context to enter the handler. Nothing is modified unless every check passes:
 * the two user writes happen before the interrupt frame is touched, so a stack
 * that cannot take the frame leaves the process exactly where it was (and the
 * caller falls back to the default action).
 */
static bool build_handler_frame(struct process *process,
                                struct interrupt_frame *frame, int signum,
                                uint64_t handler) {
    uint64_t space = process->space;
    uint64_t restorer = process->sig_restorer;

    if (!user_address_executable(space, handler)) {
        return false;
    }
    /*
     * Every handler returns through the runtime's restorer, which issues
     * SYS_SIGRETURN with the context address in rsp. Without a valid one the
     * handler could never return, so the kernel refuses to start it.
     */
    if (restorer == 0 || !user_address_executable(space, restorer)) {
        return false;
    }

    uint64_t old_rsp = frame->rsp;
    if (old_rsp <= USER_STACK_BASE + ECHOS_SIGFRAME_BYTES) {
        return false; /* no room below the interrupted stack pointer */
    }
    uint64_t sp = (old_rsp - ECHOS_SIGFRAME_BYTES) & ~(uint64_t)0xF;
    if (sp < USER_STACK_BASE) {
        return false;
    }

    struct echos_sigcontext context;
    context.r15 = frame->r15;
    context.r14 = frame->r14;
    context.r13 = frame->r13;
    context.r12 = frame->r12;
    context.r11 = frame->r11;
    context.r10 = frame->r10;
    context.r9 = frame->r9;
    context.r8 = frame->r8;
    context.rbp = frame->rbp;
    context.rdi = frame->rdi;
    context.rsi = frame->rsi;
    context.rdx = frame->rdx;
    context.rcx = frame->rcx;
    context.rbx = frame->rbx;
    context.rax = frame->rax; /* the syscall result, when there was one */
    context.rip = frame->rip;
    context.rsp = frame->rsp;
    context.rflags = frame->rflags;
    context.signum = (uint64_t)signum;
    context.saved_mask = (uint64_t)process->sig_blocked;
    /*
     * While the handler runs: the signal that was just delivered is blocked
     * (so the same class cannot recurse inside itself), the handler's own mask
     * is added, and the process mask is otherwise unchanged.
     */
    context.blocked = (uint64_t)(process->sig_blocked |
                                 (uint32_t)process->sig_handler_mask[signum] |
                                 (1u << ((uint32_t)signum - 1)));
    context.blocked &= ~(uint64_t)ECHOS_SIG_UNTRAPPABLE;
    context.magic = ECHOS_SIGFRAME_MAGIC;

    /*
     * Layout (see ECHOS_SIGFRAME_BYTES): the restorer address is at sp + 8 and
     * the context at sp + 16. The handler is entered with rsp = sp + 8, so its
     * `ret` pops the restorer from exactly where it was written and leaves rsp
     * at sp + 16 -- the context address the restorer hands to SYS_SIGRETURN.
     * Both writes resolve copy-on-write and lazy pages on the process's behalf.
     */
    if (!echos_copy_to_user(space, sp + 8, &restorer, sizeof(restorer))) {
        return false;
    }
    if (!echos_copy_to_user(space, sp + ECHOS_SIGFRAME_CONTEXT_OFFSET, &context,
                            sizeof(context))) {
        return false;
    }

    process->sig_blocked = (uint32_t)context.blocked;
    frame->rip = handler;
    frame->rsp = sp + 8;
    frame->rdi = (uint64_t)signum;
    return true;
}

bool signal_deliverable(const struct process *process) {
    if (process == NULL) {
        return false;
    }
    return (process->sig_pending & ~process->sig_blocked) != 0;
}

bool signal_interrupts_syscall(const struct process *process) {
    if (process == NULL) {
        return false;
    }
    uint32_t ready = process->sig_pending & ~process->sig_blocked;
    for (int signum = 1; signum < ECHOS_NSIG; signum++) {
        if ((ready & (1u << (signum - 1))) == 0) {
            continue;
        }
        uint64_t handler = process->sig_handler[signum];
        if (handler == ECHOS_SIG_IGN) {
            continue;
        }
        if (handler == ECHOS_SIG_DFL && signal_default_ignores(signum)) {
            continue;
        }
        if (signum == SIGCONT) {
            /* Its work was done when it was generated. */
            continue;
        }
        return true;
    }
    return false;
}

/*
 * The delivery point. Called with `frame` naming the user context the kernel is
 * about to return to. Ignores anything that is not a return to ring 3 (the
 * boot/idle thread has a CPL 0 frame and no process).
 *
 * Termination does not return: it takes the same thread_exit() path as
 * SYS_EXIT, so the scheduler frees the kernel stack and process_release()
 * frees the address space and notifies the parent exactly once.
 */
void signal_deliver_pending(struct interrupt_frame *frame) {
    if (frame == NULL || (frame->cs & 3) == 0) {
        return;
    }
    struct process *process = process_current();
    if (process == NULL || process->pid == 0) {
        return;
    }

    if (process->group_exiting) {
        thread_exit();
        return;
    }
    /* Native signal dispositions belong to the process leader. */
    if (thread_current() != process->thread) return;
    for (;;) {
        uint32_t ready = process->sig_pending & ~process->sig_blocked;
        if (ready == 0) {
            return;
        }
        int signum = __builtin_ctz(ready) + 1;
        process->sig_pending &= ~(1u << (uint32_t)(signum - 1));

        uint64_t handler = process->sig_handler[signum];
        if (handler == ECHOS_SIG_IGN) {
            continue;
        }

        if (handler != ECHOS_SIG_DFL) {
            if (build_handler_frame(process, frame, signum, handler)) {
                process->signals_delivered++;
                delivered_total++;
                continue; /* another pending signal may nest on top */
            }
            /*
             * The handler is unusable: an address that was valid when it was
             * installed is no longer mapped, the stack has no room, or the
             * restorer is gone. Taking the default action is the only safe
             * answer, and it is not silent.
             */
            kprintf("Signal      : thread \"%s\" cannot enter the %s handler "
                    "at %p (unmapped or no stack), using the default action\n",
                    process->name, signal_name(signum),
                    (void *)(uintptr_t)handler);
        }

        if (signal_default_ignores(signum)) {
            continue;
        }
        if (signum == SIGCONT) {
            continue;
        }
        if (signal_default_stops(signum)) {
            stopped_total++;
            kprintf("Signal      : thread \"%s\" stopped by %s\n", process->name,
                    signal_name(signum));
            process_stop(process, signum);
            continue;
        }

        terminated_total++;
        process_note_signal(process, signum);
        kprintf("Signal      : thread \"%s\" killed by %s\n", process->name,
                signal_name(signum));
        thread_exit();
        return; /* unreachable: thread_exit never returns */
    }
}

/* ------------------------------------------------------------------------- */
/* SYS_SIGRETURN                                                             */
/* ------------------------------------------------------------------------- */

/*
 * Restore a saved user context. `frame` is the syscall's own frame; on success
 * it is rewritten so iretq returns to the interrupted instruction instead of to
 * the restorer's caller.
 *
 * Every field is validated against what the process can already do:
 *
 *   magic    a frame the kernel built (not a stale or hand-written one),
 *   rip      inside the program window and mapped,
 *   rsp      inside the user stack and far enough from its base,
 *   rflags   only the arithmetic/trap bits, plus IF, so no IOPL/NT/VM trick.
 *
 * A refused frame restores nothing and returns -EINVAL to the restorer, which
 * the runtime treats as fatal: continuing from a half-restored context would be
 * worse than stopping.
 */
int64_t signal_return(struct process *process, struct interrupt_frame *frame) {
    if (process == NULL || frame == NULL || process->space == 0) {
        return -ECHOS_EINVAL;
    }
    uint64_t address = frame->rdi;
    if (address == 0 || (address & 7) != 0) {
        return -ECHOS_EINVAL;
    }

    struct echos_sigcontext context;
    if (!echos_copy_from_user(process->space, address, &context,
                              sizeof(context))) {
        return -ECHOS_EFAULT;
    }
    if (context.magic != ECHOS_SIGFRAME_MAGIC) {
        return -ECHOS_EINVAL;
    }
    if (!user_address_executable(process->space, context.rip)) {
        return -ECHOS_EINVAL;
    }
    if (context.rsp <= USER_STACK_BASE || context.rsp > USER_STACK_TOP) {
        return -ECHOS_EINVAL;
    }
    if ((context.rsp & 7) != 0) {
        return -ECHOS_EINVAL;
    }

    process_set_signal_blocked(process, (uint32_t)context.saved_mask);

    frame->r15 = context.r15;
    frame->r14 = context.r14;
    frame->r13 = context.r13;
    frame->r12 = context.r12;
    frame->r11 = context.r11;
    frame->r10 = context.r10;
    frame->r9 = context.r9;
    frame->r8 = context.r8;
    frame->rbp = context.rbp;
    frame->rdi = context.rdi;
    frame->rsi = context.rsi;
    frame->rdx = context.rdx;
    frame->rcx = context.rcx;
    frame->rbx = context.rbx;
    frame->rax = context.rax;
    frame->rip = context.rip;
    frame->rsp = context.rsp;
    frame->rflags = 0x202ULL | (context.rflags & SIGRETURN_RFLAGS_ALLOWED);
    return 0;
}

uint64_t signal_total_generated(void) {
    return generated_total;
}

uint64_t signal_total_delivered(void) {
    return delivered_total;
}

uint64_t signal_total_default_terminations(void) {
    return terminated_total;
}

uint64_t signal_total_stops(void) {
    return stopped_total;
}
