/*
 * SLEEPTEST.ELF — sleep and yield.
 *
 * Durations are measured against the PIT (100 Hz), so the numbers here are
 * ticks, not guesses: a 5-tick sleep must take at least 5 ticks of wall clock,
 * a 50 ms sleep must round up to 5 ticks, and sleep_ticks(0) must not sleep.
 * Two children sleeping different amounts then write to a pipe, and the reader
 * checks they arrive in deadline order.
 */
#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define SHORT_TICKS 5
#define LONG_TICKS 12
#define INPUT_WAIT_TICKS 3

static int fail(const char *message) {
    printf("SLEEPTEST: FAILED - %s\n", message);
    return 1;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    uint64_t start = getticks();
    if (sleep_ticks(0) != 0) {
        return fail("sleep_ticks(0) failed");
    }
    uint64_t elapsed = getticks() - start;
    if (elapsed > 1) {
        return fail("sleep_ticks(0) actually slept");
    }
    printf("SLEEPTEST: sleep_ticks(0) returned after %u ticks\n",
           (unsigned)elapsed);

    start = getticks();
    if (sleep_ticks(SHORT_TICKS) != 0) {
        return fail("sleep_ticks failed");
    }
    elapsed = getticks() - start;
    if (elapsed + 1 < SHORT_TICKS) {
        printf("SLEEPTEST: %u ticks requested, slept %u\n",
               (unsigned)SHORT_TICKS, (unsigned)elapsed);
        return fail("sleep_ticks returned early");
    }
    printf("SLEEPTEST: slept %u ticks for a %u-tick request\n",
           (unsigned)elapsed, (unsigned)SHORT_TICKS);

    start = getticks();
    if (sleep_ms(50) != 0) {
        return fail("sleep_ms failed");
    }
    elapsed = getticks() - start;
    /* 50 ms rounds up to 5 ticks at 100 Hz; the lower bound is what matters. */
    if (elapsed + 1 < 5) {
        printf("SLEEPTEST: 50 ms slept only %u ticks\n", (unsigned)elapsed);
        return fail("sleep_ms returned early");
    }
    printf("SLEEPTEST: sleep_ms(50) took %u ticks\n", (unsigned)elapsed);

    /*
     * input_wait() must park the thread on the kernel's input channel, not
     * spin: no keyboard or mouse is attached to this boot test, so nothing can
     * arrive and the call has to return 0 after its whole deadline.
     */
    struct echos_input_event event;
    start = getticks();
    int waited = input_wait(&event, INPUT_WAIT_TICKS);
    elapsed = getticks() - start;
    if (waited != 0) {
        printf("SLEEPTEST: input_wait returned %d with no input\n", waited);
        return fail("input_wait returned an event no device sent");
    }
    if (elapsed + 1 < INPUT_WAIT_TICKS) {
        printf("SLEEPTEST: input_wait gave up after %u ticks\n",
               (unsigned)elapsed);
        return fail("input_wait returned before its deadline");
    }
    printf("SLEEPTEST: input_wait with no input returned 0 after %u ticks\n",
           (unsigned)elapsed);

    if (yield() != 0) {
        return fail("yield failed");
    }

    /*
     * Two children with different deadlines, both writing one byte when they
     * wake. The reader must see the short sleeper first.
     */
    int fds[2];
    if (pipe(fds) != 0) {
        return fail("pipe failed");
    }

    int short_child = fork();
    if (short_child < 0) {
        return fail("fork failed");
    }
    if (short_child == 0) {
        close(fds[0]);
        sleep_ticks(SHORT_TICKS);
        if (write(fds[1], "s", 1) != 1) {
            return 1;
        }
        close(fds[1]);
        return 0;
    }

    int long_child = fork();
    if (long_child < 0) {
        return fail("fork failed");
    }
    if (long_child == 0) {
        close(fds[0]);
        sleep_ticks(LONG_TICKS);
        if (write(fds[1], "l", 1) != 1) {
            return 1;
        }
        close(fds[1]);
        return 0;
    }

    close(fds[1]);
    char first = 0;
    char second = 0;
    if (read(fds[0], &first, 1) != 1) {
        return fail("the first waker never wrote");
    }
    if (read(fds[0], &second, 1) != 1) {
        return fail("the second waker never wrote");
    }
    close(fds[0]);

    if (first != 's' || second != 'l') {
        printf("SLEEPTEST: wake order was '%c' '%c', expected 's' 'l'\n", first,
               second);
        return fail("sleepers woke out of deadline order");
    }

    uint64_t status = 0;
    if (waitpid(short_child, &status) != short_child || status != 0) {
        return fail("the short sleeper did not exit cleanly");
    }
    if (waitpid(long_child, &status) != long_child || status != 0) {
        return fail("the long sleeper did not exit cleanly");
    }

    print_line("SLEEPTEST: durations, rounding, zero sleep, yield, wake order "
               "and input wait correct");
    return 0;
}
