/*
 * SIGCHILDTEST — wait status for exit, signal death, stop and continue.
 *
 * Proves the four kinds of child state change are distinguishable, that
 * SIGCHLD's default action does not throw the status away, and that a stopped
 * child is reported once and then continued rather than lost.
 */
#include <echos/unistd.h>
#include <echos/runtime.h>
#include <echos/signal.h>
#include <echos/testutil.h>

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    test_begin("SIGCHILDTEST");

    /* 1. Normal exit: the status is the exit code (the EchOS contract). */
    {
        int pid = fork();
        if (pid == 0) {
            return 42;
        }
        uint64_t status = 0;
        test_int(test_wait(pid, 0, &status, 100), pid, "collect the exiting child");
        test_check(wexited(status), "WIFEXITED for a normal exit");
        test_int(wexitstatus(status), 42, "exit code preserved");
        test_check(!wifsignaled(status), "not reported as signalled");
    }

    /* 2. Death by signal. */
    {
        int pid = fork();
        if (pid == 0) {
            raise(SIGTERM);
            return 7; /* only reached if the signal was ignored */
        }
        uint64_t status = 0;
        test_int(test_wait(pid, 0, &status, 100), pid, "collect the killed child");
        test_check(wifsignaled(status), "WIFSIGNALED for signal death");
        test_int(wtermsig(status), SIGTERM, "the terminating signal is SIGTERM");
    }

    /* 3. SIGKILL cannot be ignored and is reported as such. */
    {
        int pid = fork();
        if (pid == 0) {
            signal(SIGKILL, SIG_IGN);
            for (;;) {
                yield();
            }
        }
        sleep_ticks(3);
        test_int(kill(pid, SIGKILL), 0, "kill(child, SIGKILL)");
        uint64_t status = 0;
        test_int(test_wait(pid, 0, &status, 100), pid, "collect the SIGKILLed child");
        test_int(wtermsig(status), SIGKILL, "SIGKILL is the terminating signal");
    }

    /* 4. Stop, report, continue, report, then exit. */
    {
        int pid = fork();
        if (pid == 0) {
            raise(SIGSTOP);      /* stops here, resumes after SIGCONT */
            sleep_ticks(2);
            return 9;
        }
        test_check(pid > 0, "fork a stoppable child");

        uint64_t status = 0;
        int collected = test_wait(pid, ECHOS_WUNTRACED, &status, 100);
        test_int(collected, pid, "WUNTRACED reports the stopped child");
        test_check(wifstopped(status), "WIFSTOPPED");
        test_int(wstopsig(status), SIGSTOP, "stopped by SIGSTOP");

        /* A second wait must not report the same stop again. */
        uint64_t again = 0;
        int repeat = waitpid_flags(pid, &again, ECHOS_WNOHANG | ECHOS_WUNTRACED);
        test_int(repeat, 0, "the same stop is not reported twice");

        test_int(kill(pid, SIGCONT), 0, "send SIGCONT");
        uint64_t cont = 0;
        int continued = test_wait(pid, ECHOS_WCONTINUED | ECHOS_WUNTRACED,
                                 &cont, 100);
        test_int(continued, pid, "WCONTINUED reports the continue");
        test_check(wifcontinued(cont), "WIFCONTINUED");

        uint64_t final = 0;
        test_int(test_wait(pid, 0, &final, 100), pid, "collect the continued child");
        test_check(wexited(final), "the continued child exited normally");
        test_int(wexitstatus(final), 9, "it kept running where it stopped");
    }

    /* 5. WNOHANG on a running child reports nothing. */
    {
        int pid = fork();
        if (pid == 0) {
            sleep_ticks(30);
            return 0;
        }
        uint64_t status = 0;
        test_int(waitpid_flags(pid, &status, ECHOS_WNOHANG), 0,
                 "WNOHANG on a running child returns 0");
        kill(pid, SIGKILL);
        (void)test_wait(pid, 0, &status, 100);
    }

    /* 6. Waiting for a pid that is not our child. */
    test_int(waitpid_flags(1, NULL, ECHOS_WNOHANG), -1,
             "waiting for a non-child is refused");
    test_int(errno, ECHOS_ECHILD, "refusal is ECHILD");

    test_end("SIGCHILDTEST");
    return (test_failures == 0) ? 0 : 1;
}
