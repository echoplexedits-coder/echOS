/*
 * SIGTEST — signal generation, delivery, handlers and default actions.
 *
 * Proves, from ring 3 and without trusting the shell's output:
 *
 *   1. a handler installed for SIGUSR1 runs in ring 3 when the signal is raised
 *      and receives the signal number;
 *   2. the interrupted code resumes exactly where it was, with its registers
 *      and stack intact (checked by a local checksum after the handler);
 *   3. SIG_IGN really ignores a signal;
 *   4. SIGKILL and SIGSTOP cannot be caught;
 *   5. an uncaught SIGTERM terminates another process with the right wait
 *      status (WIFSIGNALED / WTERMSIG).
 *
 * Exit status: 0 when every check passed, 1 otherwise.
 */
#include <echos/unistd.h>
#include <echos/runtime.h>
#include <echos/signal.h>
#include <echos/testutil.h>

static volatile int hits;
static volatile int last_signum;
static volatile int handler_depth;
static volatile int max_depth;

static void handler(int signum) {
    handler_depth++;
    if (handler_depth > max_depth) {
        max_depth = handler_depth;
    }
    hits++;
    last_signum = signum;
    handler_depth--;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    test_begin("SIGTEST");

    /* 1. A raise() reaches the handler. */
    test_check(signal(SIGUSR1, handler) != SIG_ERR, "install SIGUSR1 handler");
    hits = 0;
    test_int(raise(SIGUSR1), 0, "raise(SIGUSR1) succeeds");
    test_int(hits, 1, "handler ran once");
    test_int(last_signum, SIGUSR1, "handler saw the signal number");

    /* 2. Local state survives the round trip through the kernel frame. */
    {
        int guard[8];
        for (int i = 0; i < 8; i++) {
            guard[i] = i * 7 + 1;
        }
        uint32_t checksum = 0;
        for (int i = 0; i < 8; i++) {
            checksum += (uint32_t)guard[i];
        }
        hits = 0;
        test_int(raise(SIGUSR1), 0, "raise with live locals");
        uint32_t after = 0;
        for (int i = 0; i < 8; i++) {
            after += (uint32_t)guard[i];
        }
        test_int((int)after, (int)checksum, "locals intact after the handler");
        test_int(hits, 1, "second handler run");
    }

    /* 3. SIG_IGN. */
    test_check(signal(SIGUSR2, SIG_IGN) != SIG_ERR, "ignore SIGUSR2");
    test_int(raise(SIGUSR2), 0, "raise(SIGUSR2) succeeds while ignored");

    /* 4. Uncatchable signals. */
    test_check(signal(SIGKILL, handler) == SIG_ERR, "SIGKILL cannot be caught");
    test_check(signal(SIGSTOP, handler) == SIG_ERR, "SIGSTOP cannot be caught");

    /* 5. Default action of an uncaught signal terminates a child. */
    {
        int pid = fork();
        if (pid == 0) {
            /* Spin in ring 3 so the kill has to be delivered at an interrupt
             * boundary, not inside a syscall. */
            for (;;) {
                yield();
            }
        }
        test_check(pid > 0, "fork a victim");
        if (pid > 0) {
            sleep_ticks(5);
            test_int(kill(pid, SIGTERM), 0, "kill(victim, SIGTERM)");
            uint64_t status = 0;
            int collected = test_wait(pid, 0, &status, 100);
            test_int(collected, pid, "waitpid collected the victim");
            test_check(wifsignaled(status), "victim reports WIFSIGNALED");
            test_int(wtermsig(status), SIGTERM, "victim reports SIGTERM");
        }
    }

    /* 6. A process may not signal a process from another session. */
    {
        int pid = fork();
        if (pid == 0) {
            if (setsid() < 0) {
                return 10;
            }
            sleep_ticks(80);
            return 0;
        }
        test_check(pid > 0, "fork a different-session child");
        if (pid > 0) {
            sleep_ticks(4);
            int result = kill(pid, SIGUSR1);
            test_int(result, -1, "cross-session kill is refused");
            test_int(errno, ECHOS_EPERM, "refusal is EPERM");
            kill(pid, SIGKILL); /* the parent may still kill its own child */
            uint64_t status = 0;
            (void)test_wait(pid, 0, &status, 100);
        }
    }

    test_end("SIGTEST");
    return (test_failures == 0) ? 0 : 1;
}
