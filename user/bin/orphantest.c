/*
 * ORPHANTEST.ELF — a parent that exits before its child.
 *
 * The parent forks a child that sleeps for a while and then exits with status
 * 5, and exits immediately with status 0 without waiting. The kernel must
 * reparent the child to itself (documented orphan policy), let the child run to
 * completion, and release both slots -- with no dangling parent pointer and no
 * leaked address space. The boot test checks the counters afterwards.
 */
#include <echos/runtime.h>
#include <echos/unistd.h>

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    int child = fork();
    if (child < 0) {
        print_line("ORPHANTEST: fork failed");
        return 1;
    }
    if (child == 0) {
        /* Orphan-to-be: outlive the parent by a comfortable margin. */
        sleep_ticks(15);
        printf("ORPHANTEST: child %u finished after the parent exited\n",
               (unsigned)getpid());
        return 5;
    }

    printf("ORPHANTEST: parent %u exiting, leaving child %u behind\n",
           (unsigned)getpid(), (unsigned)child);
    return 0;
}
