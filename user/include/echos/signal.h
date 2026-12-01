/*
 * EchOS — user-space signal, job-control and terminal interface (Milestone 18).
 *
 * This header is the only place a program needs to look for process control.
 * Every wrapper is one `int 0x80` plus the errno convention; the signal numbers
 * and the disposition structure come from <echos/abi.h>, so kernel and userland
 * cannot drift apart.
 *
 * Implemented subset (deliberately not "POSIX"):
 *
 *   signal, sigaction, sigprocmask, sigpending, sigsuspend, raise, kill
 *   getpgrp, setpgid, setsid, getsid
 *   waitpid with WNOHANG/WUNTRACED/WCONTINUED and the W* status decoders
 *   tcgetattr, tcsetattr, tcgetpgrp, tcsetpgrp
 *
 * Not implemented, and refused rather than approximated: SA_SIGINFO handlers,
 * SA_NODEFER/SA_RESTART, siginfo_t, realtime signals, job-control shells other
 * than this one, terminal window sizes and TOSTOP enforcement.
 *
 * A handler must be installed with a restorer. `signal()` and `sigaction()`
 * below always pass the runtime's restorer, which is why ordinary programs
 * never have to think about it.
 */
#ifndef ECHOS_USER_SIGNAL_H
#define ECHOS_USER_SIGNAL_H

#include <echos/types.h>
#include <echos/abi.h>

/* A signal set is a bit mask; bit (signum-1) is signal `signum`. */
typedef uint64_t echos_sigset_t;

#define SIG_DFL ((void (*)(int))ECHOS_SIG_DFL)
#define SIG_IGN ((void (*)(int))ECHOS_SIG_IGN)

/*
 * The restorer the runtime installs for every handler: the kernel returns into
 * it when the handler returns, and it traps back with SYS_SIGRETURN. Provided
 * by user/runtime/syscall.S, so it needs no C frame and no stack.
 */
void __echos_signal_restorer(void);

/* Set helpers (no libc allocation, no failure). */
static inline echos_sigset_t sigemptyset(void) { return 0; }

static inline echos_sigset_t sigfillset(void) {
    return (echos_sigset_t)ECHOS_SIG_FULL_MASK;
}

static inline echos_sigset_t sigaddset(echos_sigset_t set, int signum) {
    if (signum > 0 && signum < ECHOS_NSIG) {
        set |= (echos_sigset_t)1 << (signum - 1);
    }
    return set;
}

static inline echos_sigset_t sigdelset(echos_sigset_t set, int signum) {
    if (signum > 0 && signum < ECHOS_NSIG) {
        set &= ~((echos_sigset_t)1 << (signum - 1));
    }
    return set;
}

static inline int sigismember(echos_sigset_t set, int signum) {
    if (signum <= 0 || signum >= ECHOS_NSIG) {
        return 0;
    }
    return (set & ((echos_sigset_t)1 << (signum - 1))) != 0;
}

/*
 * Install `handler` for `signum` with an empty handler mask, using the
 * runtime's restorer. Returns the previous handler, or SIG_ERR on failure
 * (EINVAL for SIGKILL/SIGSTOP or an unusable address).
 */
void (*signal(int signum, void (*handler)(int)))(int);

#define SIG_ERR ((void (*)(int))-1)

/*
 * Full form: `handler` may be SIG_DFL, SIG_IGN or a function, `mask` is
 * blocked while the handler runs. Passing `oldact` NULL skips the query.
 * The kernel fills in `restorer` itself from the runtime, so a caller that uses
 * echos_sigaction() directly must pass restorer = __echos_signal_restorer.
 */
int sigaction(int signum, const struct echos_sigaction *act,
              struct echos_sigaction *oldact);

/* Convenience: handler + mask in one call, restorer supplied by the runtime. */
int sigaction_simple(int signum, void (*handler)(int), echos_sigset_t mask);

/* how is ECHOS_SIG_BLOCK, ECHOS_SIG_UNBLOCK or ECHOS_SIG_SETMASK. */
int sigprocmask(int how, const echos_sigset_t *set, echos_sigset_t *oldset);

/* Signals that are pending and not blocked. */
int sigpending(echos_sigset_t *set);

/*
 * Atomically replace the mask with `*mask` and wait for a signal that is not
 * blocked. Always returns -1 with EINTR once a handler has run (or the process
 * was stopped and continued); the previous mask is restored first.
 */
int sigsuspend(const echos_sigset_t *mask);

/* Send `signum` to this process. */
int raise(int signum);

/*
 * Send `signum` to `pid`:
 *   pid > 0    that process
 *   pid == 0   every process in the caller's group
 *   pid == -1  every process in the caller's session
 *   pid < -1   every process in group -pid
 * `signum` 0 only checks that the target exists and may be signalled.
 * A process may signal itself, its own children, and anything in its session.
 */
int kill(int pid, int signum);

/* Session of `pid` (0 means the caller). */
int getsid(int pid);

/* ---- waiting with job-control options ----------------------------------- */

/* waitpid() with options: ECHOS_WNOHANG, ECHOS_WUNTRACED, ECHOS_WCONTINUED. */
int waitpid_flags(int pid, uint64_t *status, int options);

/* Wait for any child in process group `pgid`. */
int waitpgid(int pgid, uint64_t *status, int options);

/* Status decoders, on the encoding in <echos/abi.h>. */
static inline int wexited(uint64_t status) { return ECHOS_WEXITED(status); }

static inline int wexitstatus(uint64_t status) {
    return ECHOS_WEXITSTATUS(status);
}

static inline int wifsignaled(uint64_t status) {
    return ECHOS_WIFSIGNALED(status);
}

static inline int wtermsig(uint64_t status) { return ECHOS_WTERMSIG(status); }

static inline int wifstopped(uint64_t status) {
    return ECHOS_WIFSTOPPED(status);
}

static inline int wstopsig(uint64_t status) { return ECHOS_WSTOPSIG(status); }

static inline int wifcontinued(uint64_t status) {
    return ECHOS_WIFCONTINUED(status);
}

/* ---- terminal ----------------------------------------------------------- */

/* Settings of the console terminal. fd must be 0, 1 or 2. */
int tcgetattr(int fd, struct echos_termios *settings);

/* Apply settings now (all three actions behave the same here). */
int tcsetattr(int fd, int action, const struct echos_termios *settings);

/* Foreground process group of the terminal. */
int tcgetpgrp(int fd);

/* Put `pgrp` in the foreground. Only a process in the terminal's session. */
int tcsetpgrp(int fd, int pgrp);

#endif /* ECHOS_USER_SIGNAL_H */
