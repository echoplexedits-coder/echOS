/*
 * EchOS — shared helpers for the Milestone 18 test programs.
 *
 * Every test prints one machine-readable line per check and one summary line,
 * so a harness can verify behaviour without scraping the shell's output, and
 * every wait is bounded: a test that deadlocks is a failed test, not a hung
 * boot. The exit status is 0 only when every check passed.
 *
 * Header-only on purpose: each test program is a single translation unit, and
 * the alternative (a new library object) would add a dependency to every build
 * for the sake of twenty lines.
 */
#ifndef ECHOS_TESTUTIL_H
#define ECHOS_TESTUTIL_H

#include <echos/unistd.h>
#include <echos/runtime.h>

static int test_checks;
static int test_failures;

static void test_begin(const char *name) {
    test_checks = 0;
    test_failures = 0;
    printf("TEST-BEGIN %s\n", name);
}

static __attribute__((unused)) int test_check(int condition,
                                              const char *what) {
    test_checks++;
    if (condition) {
        printf("CHECK ok   %s\n", what);
        return 1;
    }
    test_failures++;
    printf("CHECK FAIL %s\n", what);
    return 0;
}

static __attribute__((unused)) int test_int(int value, int expected,
                                            const char *what) {
    test_checks++;
    if (value == expected) {
        printf("CHECK ok   %s (%d)\n", what, value);
        return 1;
    }
    test_failures++;
    printf("CHECK FAIL %s: got %d expected %d\n", what, value, expected);
    return 0;
}

static __attribute__((unused)) void test_end(const char *name) {
    printf("TEST-END %s checks=%d failures=%d\n", name, test_checks,
           test_failures);
}

/*
 * Wait for `pid` with a deadline. Returns the collected pid, 0 when `options`
 * included WNOHANG and nothing changed yet (not used here), or -1 when the
 * deadline passed -- in which case the child is killed and collected so the
 * test leaks nothing.
 */
static __attribute__((unused)) int test_wait(int pid, int options,
                                             uint64_t *status,
                                             uint64_t timeout_ticks) {
    uint64_t deadline = getticks() + timeout_ticks;
    for (;;) {
        uint64_t raw = 0;
        int result = waitpid_flags(pid, &raw, options | ECHOS_WNOHANG);
        if (result != 0) {
            if (status != NULL) {
                *status = raw;
            }
            return result;
        }
        if (getticks() > deadline) {
            kill(pid, SIGKILL);
            (void)waitpid_flags(pid, &raw, 0);
            if (status != NULL) {
                *status = raw;
            }
            return -1;
        }
        sleep_ticks(1);
    }
}

/* Wait for a whole process group with the same deadline discipline. */
static __attribute__((unused)) int test_wait_group(int pgid, int options,
                                                   uint64_t *status,
                                                   uint64_t timeout_ticks) {
    uint64_t deadline = getticks() + timeout_ticks;
    for (;;) {
        uint64_t raw = 0;
        int result = waitpid_flags(-pgid, &raw, options | ECHOS_WNOHANG);
        if (result != 0) {
            if (status != NULL) {
                *status = raw;
            }
            return result;
        }
        if (getticks() > deadline) {
            kill(-pgid, SIGKILL);
            while (waitpid_flags(-pgid, &raw, ECHOS_WNOHANG) > 0) {
            }
            if (status != NULL) {
                *status = raw;
            }
            return -1;
        }
        sleep_ticks(1);
    }
}

#endif /* ECHOS_TESTUTIL_H */
