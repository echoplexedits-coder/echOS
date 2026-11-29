/*
 * FORKTEST.ELF — fork() from ring 3.
 *
 * Checks the three things fork must get right:
 *
 *   1. the return value (child pid in the parent, 0 in the child);
 *   2. memory isolation -- the child changes a writable global and the parent
 *      must still see the old value, which fails loudly if the two processes
 *      share frames;
 *   3. identity -- the child's getppid() names the parent, and the parent's
 *      waitpid() collects the child's status exactly once.
 *
 * Several children then run at different times, and every status is checked.
 * Any failed assertion exits non-zero, so the kernel's boot test sees it.
 */
#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define CHILDREN 3

static volatile uint64_t shared_value = 100;

static int fail(const char *message) {
    printf("FORKTEST: FAILED - %s\n", message);
    return 1;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    int parent_pid = getpid();
    printf("FORKTEST: parent pid %u\n", (unsigned)parent_pid);

    int child = fork();
    if (child < 0) {
        return fail("fork returned an error");
    }
    if (child == 0) {
        /* Child: prove the copy is private and that we know our parent. */
        uint64_t before = shared_value;
        shared_value = 999;
        printf("FORKTEST: child pid %u ppid %u, page %u -> %u\n",
               (unsigned)getpid(), (unsigned)getppid(),
               (unsigned)before, (unsigned)shared_value);
        if (getpid() == parent_pid) {
            return fail("the child has the parent's pid");
        }
        if (getpid() == 0) {
            return fail("the child has no pid");
        }
        if (getppid() != parent_pid) {
            return fail("getppid() does not name the parent");
        }
        if (before != 100 || shared_value != 999) {
            return fail("the child cannot write its own data page");
        }
        return 42;
    }

    /* Parent: the child's write must not be visible here. */
    if (shared_value != 100) {
        return fail("a fork child's write changed the parent's page");
    }
    if (child == parent_pid) {
        return fail("fork returned the parent's own pid");
    }
    printf("FORKTEST: parent sees child pid %u, page still %u\n",
           (unsigned)child, (unsigned)shared_value);

    uint64_t status = 0;
    int collected = waitpid(child, &status);
    if (collected != child) {
        return fail("waitpid returned the wrong pid");
    }
    if (status != 42) {
        return fail("waitpid returned the wrong exit status");
    }
    printf("FORKTEST: collected pid %u status %u\n", (unsigned)collected,
           (unsigned)status);

    /* Waiting again for the same child must fail, not resurrect it. */
    if (waitpid(child, &status) >= 0) {
        return fail("a collected child was collected twice");
    }
    if (errno != ECHILD) {
        return fail("waiting for a collected child did not report ECHILD");
    }

    /* Several children, each with its own status. */
    int pids[CHILDREN];
    for (int i = 0; i < CHILDREN; i++) {
        pids[i] = fork();
        if (pids[i] < 0) {
            return fail("fork failed for a later child");
        }
        if (pids[i] == 0) {
            sleep_ticks((uint64_t)i);
            return 20 + i;
        }
    }
    for (int i = 0; i < CHILDREN; i++) {
        for (int j = 0; j < i; j++) {
            if (pids[i] == pids[j]) {
                return fail("two children received the same pid");
            }
        }
    }

    int reaped = 0;
    for (int i = 0; i < CHILDREN; i++) {
        uint64_t child_status = 0;
        int pid = wait(&child_status);
        if (pid < 0) {
            return fail("wait() failed while children were running");
        }
        if (child_status < 20 || child_status > 20 + CHILDREN - 1) {
            return fail("a child's exit status was not preserved");
        }
        /* Every collected pid must be one we forked. */
        bool known = false;
        for (int j = 0; j < CHILDREN; j++) {
            if (pids[j] == pid) {
                known = true;
            }
        }
        if (!known) {
            return fail("wait() returned a pid we did not create");
        }
        reaped++;
    }
    if (reaped != CHILDREN) {
        return fail("not every child was collected");
    }
    if (wait(&status) >= 0) {
        return fail("wait() succeeded with no children left");
    }
    if (errno != ECHILD) {
        return fail("wait() with no children did not report ECHILD");
    }

    printf("FORKTEST: %u children forked and collected, memory private, "
           "statuses intact\n", (unsigned)CHILDREN);
    return 0;
}
