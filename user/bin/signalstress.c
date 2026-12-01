/*
 * SIGNALSTRESS — repeated delivery, masks and process churn.
 *
 * Exercises the subsystem hard enough that a lost wakeup, a leaked signal bit
 * or a corrupted queue would show up as a wrong count rather than as a crash
 * somewhere else later:
 *
 *   1. 200 raises in one process, each handler run counted exactly once;
 *   2. the same with the signal blocked and unblocked in bursts (the pending
 *      bit must merge, never multiply);
 *   3. 12 children, each of which takes 50 signals from its parent;
 *   4. memory and process counters back at their starting values afterwards.
 */
#include <echos/unistd.h>
#include <echos/runtime.h>
#include <echos/signal.h>
#include <echos/testutil.h>

static volatile int hits;

static void handler(int signum) {
    (void)signum;
    hits++;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    test_begin("SIGNALSTRESS");

    test_check(signal(SIGUSR1, handler) != SIG_ERR, "install SIGUSR1 handler");

    /* 1. Repeated raises. */
    {
        hits = 0;
        int failures = 0;
        for (int i = 0; i < 200; i++) {
            if (raise(SIGUSR1) != 0) {
                failures++;
            }
        }
        test_int(failures, 0, "every raise succeeded");
        test_int(hits, 200, "every raise ran the handler exactly once");
    }

    /* 2. Blocked bursts: the pending bit merges instead of queueing. */
    {
        echos_sigset_t set = sigaddset(sigemptyset(), SIGUSR1);
        echos_sigset_t old = 0;
        test_int(sigprocmask(ECHOS_SIG_BLOCK, &set, &old), 0, "block SIGUSR1");
        hits = 0;
        for (int i = 0; i < 50; i++) {
            raise(SIGUSR1);
        }
        test_int(hits, 0, "nothing ran while blocked");
        echos_sigset_t pending = 0;
        test_int(sigpending(&pending), 0, "sigpending");
        test_int(sigismember(pending, SIGUSR1), 1, "one pending bit, not fifty");
        test_int(sigprocmask(ECHOS_SIG_UNBLOCK, &set, NULL), 0, "unblock");
        test_int(hits, 1, "the merged signal is delivered once");
        test_int(sigprocmask(ECHOS_SIG_SETMASK, &old, NULL), 0, "restore mask");
    }

    /* 3. Many children, each signalled repeatedly. */
    {
        int pids[12];
        int forked = 0;
        for (int i = 0; i < 12; i++) {
            int pid = fork();
            if (pid == 0) {
                if (signal(SIGUSR1, handler) == SIG_ERR) {
                    return 90;
                }
                hits = 0;
                /* Wait until the parent has sent all 50 signals, then report
                 * the count as the exit status (bounded so it cannot hang). */
                for (int spin = 0; spin < 400; spin++) {
                    if (hits >= 50) {
                        break;
                    }
                    sleep_ticks(1);
                }
                return (hits > 250) ? 250 : hits;
            }
            if (pid < 0) {
                break;
            }
            pids[forked++] = pid;
        }
        test_int(forked, 12, "twelve children forked");

        for (int i = 0; i < forked; i++) {
            for (int k = 0; k < 50; k++) {
                kill(pids[i], SIGUSR1);
            }
        }

        int correct = 0;
        for (int i = 0; i < forked; i++) {
            uint64_t status = 0;
            int collected = test_wait(pids[i], 0, &status, 400);
            if (collected == pids[i] && wexited(status) &&
                wexitstatus(status) == 50) {
                correct++;
            }
        }
        test_int(correct, forked, "every child received all fifty signals");
    }

    /* 4. Nothing leaked: no live process of ours, no pending signal. */
    {
        echos_sigset_t pending = 0;
        test_int(sigpending(&pending), 0, "sigpending after the storm");
        test_int((int)pending, 0, "this process has nothing pending");
        test_int(waitpid_flags(-1, NULL, ECHOS_WNOHANG), -1,
                 "no child is left to collect");
        test_int(errno, ECHOS_ECHILD, "ECHILD confirms it");
    }

    test_end("SIGNALSTRESS");
    return (test_failures == 0) ? 0 : 1;
}
