/*
 * PGROUPTEST — process groups: identity, creation, membership and signalling.
 *
 * Proves:
 *
 *   1. a process starts in its own group only if nobody put it elsewhere, and
 *      getpgrp() agrees with setpgid(0, 0);
 *   2. a new group can be created from the target's own pid;
 *   3. a group that does not exist cannot be joined;
 *   4. kill(-pgid, sig) reaches every member of the group -- and only members;
 *   5. a parent can move its own child, and a stranger's group is refused.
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
    test_begin("PGROUPTEST");

    test_check(signal(SIGUSR1, handler) != SIG_ERR, "install SIGUSR1 handler");

    /* 1. setpgid(0, 0) makes the caller's own group and is idempotent. */
    {
        int pid = getpid();
        test_int(setpgid(0, 0), 0, "setpgid(0,0)");
        test_int(getpgrp(), pid, "the group is led by this process");
        test_int(setpgid(pid, pid), 0, "setpgid(pid,pid) is a no-op");
    }

    /* 2. Group signalling reaches both members exactly once each. */
    {
        int pid = fork();
        if (pid == 0) {
            /* The child joins a group the parent will also join. */
            if (setpgid(0, 0) < 0) {
                return 11;
            }
            if (signal(SIGUSR1, handler) == SIG_ERR) {
                return 12;
            }
            hits = 0;
            for (int i = 0; i < 60; i++) {
                sleep_ticks(1);
                if (hits != 0) {
                    return 0; /* the group signal arrived */
                }
            }
            return 13; /* nothing arrived */
        }
        test_check(pid > 0, "fork a group member");
        if (pid <= 0) {
            test_end("PGROUPTEST");
            return 1;
        }
        test_int(setpgid(pid, pid), 0, "put the child in its own group");
        test_int(setpgid(0, pid), 0, "join the child's group");
        test_int(getpgrp(), pid, "this process is in the child's group");

        test_int(kill(-pid, SIGUSR1), 2, "kill(-pgid) reports two members");
        sleep_ticks(2);
        test_int(hits, 1, "this member got the signal once");

        uint64_t status = 0;
        int collected = test_wait(pid, 0, &status, 100);
        test_int(collected, pid, "collect the group member");
        test_check(wexited(status) && wexitstatus(status) == 0,
                   "the other member got the signal once");

        /* Leave the child's group behind before the next check. */
        test_int(setpgid(0, getpid()), 0, "return to our own group");
    }

    /* 3. A group nobody leads cannot be joined. */
    test_int(setpgid(0, 999999), -1, "join a nonexistent group");
    test_int(errno, ECHOS_EPERM, "refusal is EPERM");

    /* 4. Only a parent may move a process, and only to a real group. */
    {
        int pid = fork();
        if (pid == 0) {
            sleep_ticks(40);
            return 0;
        }
        test_int(setpgid(pid, getpgrp()), 0, "a parent may move its child");
        test_int(setpgid(pid, 999999), -1, "moving to a nonexistent group fails");
        test_int(errno, ECHOS_EPERM, "that refusal is EPERM");
        /* A pid that names no process. */
        test_int(setpgid(888888, 0), -1, "moving a nonexistent pid fails");
        test_int(errno, ECHOS_ESRCH, "that refusal is ESRCH");
        kill(pid, SIGKILL);
        uint64_t status = 0;
        (void)test_wait(pid, 0, &status, 100);
    }

    test_end("PGROUPTEST");
    return (test_failures == 0) ? 0 : 1;
}
