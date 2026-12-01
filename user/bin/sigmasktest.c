/*
 * SIGMASKTEST — pending signals, masks, sigpending and sigsuspend.
 *
 * Proves:
 *
 *   1. a blocked signal stays pending and the handler does not run;
 *   2. sigpending() reports it;
 *   3. unblocking delivers it;
 *   4. SIGKILL/SIGSTOP cannot be blocked (the mask the kernel reports back is
 *      the sanitised one);
 *   5. sigsuspend() waits for a signal and returns -1/EINTR after the handler;
 *   6. the previous mask is restored afterwards.
 */
#include <echos/unistd.h>
#include <echos/runtime.h>
#include <echos/signal.h>
#include <echos/testutil.h>

static volatile int hits;
static volatile int last;

static void handler(int signum) {
    hits++;
    last = signum;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    test_begin("SIGMASKTEST");

    test_check(signal(SIGUSR1, handler) != SIG_ERR, "install SIGUSR1 handler");

    /* 1 + 2 + 3: block, raise, observe pending, unblock. */
    {
        echos_sigset_t set = sigaddset(sigemptyset(), SIGUSR1);
        echos_sigset_t old = 0;
        test_int(sigprocmask(ECHOS_SIG_BLOCK, &set, &old), 0,
                 "block SIGUSR1");
        test_int((int)sigismember(old, SIGUSR1), 0,
                 "SIGUSR1 was not blocked before");

        hits = 0;
        test_int(raise(SIGUSR1), 0, "raise while blocked");

        echos_sigset_t pending = 0;
        test_int(sigpending(&pending), 0, "sigpending works");
        test_int(sigismember(pending, SIGUSR1), 1, "SIGUSR1 is pending");
        test_int(hits, 0, "handler did not run while blocked");

        test_int(sigprocmask(ECHOS_SIG_UNBLOCK, &set, NULL), 0,
                 "unblock SIGUSR1");
        test_int(hits, 1, "handler ran after unblocking");
        test_int(last, SIGUSR1, "handler saw SIGUSR1");
        test_int(sigpending(&pending), 0, "sigpending after delivery");
        test_int(sigismember(pending, SIGUSR1), 0, "nothing is pending now");
    }

    /* 4. Untrappable signals cannot be blocked. */
    {
        echos_sigset_t set = sigemptyset();
        set = sigaddset(set, SIGKILL);
        set = sigaddset(set, SIGSTOP);
        echos_sigset_t old = 0;
        test_int(sigprocmask(ECHOS_SIG_BLOCK, &set, &old), 0,
                 "ask to block SIGKILL and SIGSTOP");
        echos_sigset_t now = 0;
        test_int(sigprocmask(ECHOS_SIG_BLOCK, NULL, &now), 0, "read the mask");
        test_int((int)sigismember(now, SIGKILL), 0, "SIGKILL stays unblocked");
        test_int((int)sigismember(now, SIGSTOP), 0, "SIGSTOP stays unblocked");
        test_int(sigprocmask(ECHOS_SIG_SETMASK, &old, NULL), 0, "restore mask");
    }

    /* 5 + 6. sigsuspend waits for a signal and restores the mask. */
    {
        echos_sigset_t blocked = sigaddset(sigemptyset(), SIGUSR2);
        echos_sigset_t old = 0;
        test_int(sigprocmask(ECHOS_SIG_BLOCK, &blocked, &old), 0,
                 "block SIGUSR2 before sigsuspend");

        int pid = fork();
        if (pid == 0) {
            /* The child gives the parent time to reach sigsuspend(). */
            sleep_ticks(10);
            kill(getppid(), SIGUSR1);
            return 0;
        }
        test_check(pid > 0, "fork the signaller");

        hits = 0;
        echos_sigset_t wait_mask = sigemptyset(); /* SIGUSR1 is not blocked */
        int result = sigsuspend(&wait_mask);
        test_int(result, -1, "sigsuspend returns -1");
        test_int(errno, ECHOS_EINTR, "sigsuspend reports EINTR");
        test_int(hits, 1, "the handler ran during sigsuspend");

        echos_sigset_t now = 0;
        test_int(sigprocmask(ECHOS_SIG_BLOCK, NULL, &now), 0, "read the mask");
        test_int((int)sigismember(now, SIGUSR2), 1,
                 "the pre-sigsuspend mask is restored");
        test_int(sigprocmask(ECHOS_SIG_SETMASK, &old, NULL), 0,
                 "restore the original mask");

        uint64_t status = 0;
        if (pid > 0) {
            (void)test_wait(pid, 0, &status, 100);
        }
    }

    /* 7. Bad arguments are refused, not guessed at. */
    test_int(sigprocmask(99, NULL, NULL), -1, "unknown sigprocmask action");
    test_int(errno, ECHOS_EINVAL, "unknown action is EINVAL");
    test_int(raise(0), -1, "signal 0 is not a valid raise");
    test_int(errno, ECHOS_EINVAL, "signal 0 is EINVAL");
    test_int(raise(ECHOS_NSIG), -1, "out-of-range signal is refused");

    test_end("SIGMASKTEST");
    return (test_failures == 0) ? 0 : 1;
}
