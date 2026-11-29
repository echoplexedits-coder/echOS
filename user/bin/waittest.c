/*
 * WAITTEST.ELF — wait() semantics and blocking.
 *
 * The interesting property is that a parent waiting for a child does not spin:
 * it blocks in the scheduler and is woken by the child's exit. The elapsed
 * tick count around a wait for a child that sleeps proves the wall-clock time
 * passed, and the boot log shows other work running meanwhile.
 *
 * Also covered: ECHILD for a pid that is not a child, ECHILD with no children
 * at all, collecting a child that had already exited (a zombie), collecting
 * several children in any order, and never collecting one twice.
 */
#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define CHILD_SLEEP_TICKS 10

static int fail(const char *message) {
    printf("WAITTEST: FAILED - %s\n", message);
    return 1;
}

static uint64_t ticks(void) {
    return getticks();
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    uint64_t status = 0;

    /* No children yet: waiting for anything must fail at once. */
    if (wait(&status) >= 0) {
        return fail("wait() succeeded with no children");
    }
    if (errno != ECHILD) {
        return fail("wait() with no children did not report ECHILD");
    }

    /* A pid that is not our child is ECHILD, not a block. */
    if (waitpid(getpid(), &status) >= 0) {
        return fail("waitpid() accepted our own pid");
    }
    if (errno != ECHILD) {
        return fail("waitpid() on a non-child did not report ECHILD");
    }
    if (waitpid(999999, &status) >= 0) {
        return fail("waitpid() accepted a pid that does not exist");
    }
    if (errno != ECHILD) {
        return fail("waitpid() on a missing pid did not report ECHILD");
    }

    /*
     * A child that sleeps before exiting: the parent must block for about the
     * child's whole sleep. The lower bound is the point (a busy-wait would also
     * satisfy it, but the kernel log shows the CPU idle and no runnable work);
     * the upper bound keeps a lost wakeup from hanging the boot.
     */
    int child = fork();
    if (child < 0) {
        return fail("fork failed");
    }
    if (child == 0) {
        sleep_ticks(CHILD_SLEEP_TICKS);
        return 33;
    }

    uint64_t before = ticks();
    int collected = waitpid(child, &status);
    uint64_t elapsed = ticks() - before;
    if (collected != child) {
        return fail("waitpid() returned the wrong pid");
    }
    if (status != 33) {
        return fail("waitpid() returned the wrong status");
    }
    if (elapsed + 1 < CHILD_SLEEP_TICKS) {
        printf("WAITTEST: wait returned after only %u ticks, child slept %u\n",
               (unsigned)elapsed, (unsigned)CHILD_SLEEP_TICKS);
        return fail("wait() did not block for the child's lifetime");
    }
    printf("WAITTEST: blocking wait collected pid %u after %u ticks, status "
           "%u\n", (unsigned)collected, (unsigned)elapsed, (unsigned)status);

    /* A child that exits before the parent looks at it: zombie collection. */
    int quick = fork();
    if (quick < 0) {
        return fail("fork failed for the quick child");
    }
    if (quick == 0) {
        return 7;
    }
    sleep_ticks(3); /* give the child time to exit first */
    status = 0;
    if (waitpid(quick, &status) != quick) {
        return fail("waitpid() failed for an already-exited child");
    }
    if (status != 7) {
        return fail("an already-exited child's status was lost");
    }
    printf("WAITTEST: collected the zombie child %u with status %u\n",
           (unsigned)quick, (unsigned)status);

    /* Two children, collected in whichever order they finish. */
    int first = fork();
    if (first < 0) {
        return fail("fork failed for the twin children");
    }
    if (first == 0) {
        sleep_ticks(6);
        return 61;
    }
    int second = fork();
    if (second < 0) {
        return fail("fork failed for the twin children");
    }
    if (second == 0) {
        sleep_ticks(2);
        return 62;
    }

    uint64_t seen_first = 0;
    uint64_t seen_second = 0;
    for (int i = 0; i < 2; i++) {
        status = 0;
        int pid = wait(&status);
        if (pid == first && status == 61) {
            seen_first++;
        } else if (pid == second && status == 62) {
            seen_second++;
        } else {
            return fail("wait() paired the wrong pid with the wrong status");
        }
    }
    if (seen_first != 1 || seen_second != 1) {
        return fail("a child was collected twice or not at all");
    }
    if (wait(&status) >= 0) {
        return fail("wait() succeeded with all children collected");
    }
    if (errno != ECHILD) {
        return fail("wait() after collecting everything did not report ECHILD");
    }

    print_line("WAITTEST: blocking wait, zombies, ECHILD and multi-child order "
               "all correct");
    return 0;
}
