/*
 * SESSIONTEST — sessions: creation, inheritance and the signalling boundary.
 *
 * Proves:
 *
 *   1. setsid() makes the caller a session leader and resets its group;
 *   2. getsid() reports the caller's own session and a child's;
 *   3. a child inherits the session and its group survives fork;
 *   4. processes in one session may signal each other;
 *   5. a process in another session cannot be signalled (EPERM), which is the
 *      rule that keeps one terminal's jobs away from another's.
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
    test_begin("SESSIONTEST");

    test_check(signal(SIGUSR1, handler) != SIG_ERR, "install SIGUSR1 handler");

    /* 1 + 2. This process starts a session of its own. */
    int sid = setsid();
    test_check(sid > 0, "setsid() returns the new session id");
    test_int(getpid(), sid, "the caller leads its own session");
    test_int(getsid(0), sid, "getsid(0) reports it");
    test_int(getpgrp(), sid, "the group was reset to the new session id");

    /* 3. A child inherits it; a signal from the session reaches it. */
    {
        int pid = fork();
        if (pid == 0) {
            /*
             * Clear the counter first. The parent sends SIGUSR1 as soon as fork
             * returns, so the signal can be delivered at the boundary of any
             * later syscall -- including getsid() or signal() below. Resetting
             * after them discarded the delivery that had already happened and
             * made this check fail with a real kernel that was behaving.
             */
            hits = 0;
            if (getsid(0) != sid) {
                return 21;
            }
            if (signal(SIGUSR1, handler) == SIG_ERR) {
                return 22;
            }
            for (int i = 0; i < 60; i++) {
                sleep_ticks(1);
                if (hits != 0) {
                    return 0;
                }
            }
            return 23;
        }
        test_check(pid > 0, "fork a child in this session");
        if (pid <= 0) {
            test_end("SESSIONTEST");
            return 1;
        }
        test_int(getsid(pid), sid, "getsid(child) is this session");
        sleep_ticks(3);
        test_int(kill(pid, SIGUSR1), 0, "an in-session signal is allowed");
        uint64_t status = 0;
        int collected = test_wait(pid, 0, &status, 100);
        test_int(collected, pid, "collect the in-session child");
        test_check(wexited(status) && wexitstatus(status) == 0,
                   "the child received it");
    }

    /* 4. kill(-1) reaches every process in the caller's session. */
    {
        int pid = fork();
        if (pid == 0) {
            if (signal(SIGUSR1, handler) == SIG_ERR) {
                return 24;
            }
            hits = 0;
            for (int i = 0; i < 60; i++) {
                sleep_ticks(1);
                if (hits != 0) {
                    return 0;
                }
            }
            return 25;
        }
        sleep_ticks(5);
        /*
         * Reset before the call, not after: the signal is delivered at the
         * kill() syscall boundary, so the handler has already run by the time
         * kill() returns.
         */
        hits = 0;
        int sent = kill(-1, SIGUSR1);
        test_check(sent >= 2, "kill(-1) reached the session");
        test_int(hits, 1, "the caller was among them");
        uint64_t status = 0;
        (void)test_wait(pid, 0, &status, 100);
        test_check(wexited(status) && wexitstatus(status) == 0,
                   "the session peer received it too");
    }

    /* 5. A process in a different session cannot be signalled. */
    {
        int pid = fork();
        if (pid == 0) {
            if (setsid() <= 0) {
                return 26;
            }
            sleep_ticks(60);
            return 0;
        }
        sleep_ticks(4);
        test_int(kill(pid, SIGUSR1), -1, "cross-session kill is refused");
        test_int(errno, ECHOS_EPERM, "refusal is EPERM");
        test_int(getsid(pid), -1, "getsid across sessions is refused too");
        test_int(errno, ECHOS_EPERM, "that refusal is EPERM as well");
        kill(pid, SIGKILL);
        uint64_t status = 0;
        (void)test_wait(pid, 0, &status, 100);
    }

    test_end("SESSIONTEST");
    return (test_failures == 0) ? 0 : 1;
}
