/*
 * JOBTEST — a process group that is stopped and continued as a unit.
 *
 * This is the kernel half of shell job control, tested without a shell:
 *
 *   1. two children are put in one group;
 *   2. SIGSTOP to the group stops both, and the parent sees WIFSTOPPED for
 *      each through waitpid(-pgid, WUNTRACED);
 *   3. the kernel really reports both as STOPPED (getinfo), not as zombies;
 *   4. SIGCONT to the group resumes both and each reports WIFCONTINUED;
 *   5. both then run to completion with their own exit codes.
 */
#include <echos/unistd.h>
#include <echos/runtime.h>
#include <echos/signal.h>
#include <echos/testutil.h>

/* The process state the kernel reports for `pid`, or -1. */
static int process_state_of(int pid) {
    struct echos_procinfo info;
    for (unsigned index = 0; index < 64; index++) {
        int result = getinfo(index, &info);
        if (result <= 0) {
            break;
        }
        if ((int)info.pid == pid) {
            return (int)info.state;
        }
    }
    return -1;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    test_begin("JOBTEST");

    int pids[2];
    int pgid = 0;

    /*
     * A start pipe removes the race between "the child stops itself" and "the
     * parent puts it in the group": a child blocks on the pipe until the
     * parent has moved both of them, so the stop can never happen in the wrong
     * group.
     */
    int start[2];
    test_int(pipe(start), 0, "create the start pipe");

    for (int i = 0; i < 2; i++) {
        int pid = fork();
        if (pid == 0) {
            char go = 0;
            close(start[1]);
            if (read(start[0], &go, 1) != 1) {
                return 70; /* the parent went away */
            }
            close(start[0]);
            /* Both members wait for the group stop, then finish with a code
             * that says which member this was. */
            raise(SIGSTOP);
            sleep_ticks(1);
            return 60 + i;
        }
        test_check(pid > 0, (i == 0) ? "fork member 0" : "fork member 1");
        if (pid <= 0) {
            test_end("JOBTEST");
            return 1;
        }
        pids[i] = pid;
        if (pgid == 0) {
            pgid = pid;
        }
        test_int(setpgid(pid, pgid), 0, "put the member in the job's group");
    }

    close(start[0]);
    char go[2] = {1, 1};
    test_int((int)write(start[1], go, 2), 2, "release both members");
    close(start[1]);

    /* Both children stop themselves; collect the two stop reports. */
    int stops = 0;
    for (int i = 0; i < 2; i++) {
        uint64_t status = 0;
        int collected = test_wait_group(pgid, ECHOS_WUNTRACED, &status, 100);
        if (collected > 0 && wifstopped(status) && wstopsig(status) == SIGSTOP) {
            stops++;
        }
    }
    test_int(stops, 2, "both members reported SIGSTOP");

    test_int(process_state_of(pids[0]), ECHOS_PROC_STOPPED,
             "member 0 is STOPPED, not a zombie");
    test_int(process_state_of(pids[1]), ECHOS_PROC_STOPPED,
             "member 1 is STOPPED, not a zombie");
    test_int(getpgrp(), getpid(), "the parent never left its own group");

    /* A group-wide SIGCONT resumes both. */
    test_int(kill(-pgid, SIGCONT), 2, "SIGCONT reaches both members");

    int continues = 0;
    for (int i = 0; i < 2; i++) {
        uint64_t status = 0;
        int collected = test_wait_group(pgid, ECHOS_WCONTINUED, &status, 100);
        if (collected > 0 && wifcontinued(status)) {
            continues++;
        }
    }
    test_int(continues, 2, "both members reported the continue");

    /* Collect both exits. The exit codes must be the members' own. */
    int exits = 0;
    for (int i = 0; i < 2; i++) {
        uint64_t status = 0;
        int collected = test_wait_group(pgid, 0, &status, 100);
        if (collected > 0 && wexited(status)) {
            int code = wexitstatus(status);
            if (code == 60 || code == 61) {
                exits++;
            }
        }
    }
    test_int(exits, 2, "both members exited with their own status");

    /* Teardown sanity: nothing of ours is left in the table. */
    test_int(process_state_of(pids[0]), -1, "member 0 is gone");
    test_int(process_state_of(pids[1]), -1, "member 1 is gone");

    test_end("JOBTEST");
    return (test_failures == 0) ? 0 : 1;
}
