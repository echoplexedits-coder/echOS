/*
 * PROCESS.ELF — process information and a non-zero exit status.
 *
 * Reports the pid the kernel assigned, the timer tick it started at, does a
 * measurable amount of work (summing a range the compiler cannot fold away),
 * reports how long that took in ticks, and exits with status 7 so the kernel's
 * exit-status reporting is exercised with a non-zero value.
 */

#include <echos/runtime.h>
#include <echos/unistd.h>

#define WORK_ITERATIONS 200000ULL
#define EXIT_STATUS 7

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    int pid = getpid();
    uint64_t start = getticks();

    print("PROCESS: pid ");
    print_int(pid);
    print(", started at tick ");
    print_uint(start);
    print_line("");

    volatile uint64_t sum = 0;
    for (uint64_t i = 1; i <= WORK_ITERATIONS; i++) {
        sum += i;
    }

    uint64_t elapsed = getticks() - start;
    print("PROCESS: summed 1..200000 = ");
    print_uint(sum);
    print(", elapsed ticks ");
    print_uint(elapsed);
    print_line("");

    /*
     * A syscall number the kernel does not know must come back as -ENOSYS,
     * not as a fabricated success and not by killing the caller. The kernel
     * counts this rejection too, so the boot test can assert it happened.
     */
    long unknown = echos_syscall3(999, 0, 0, 0);
    print("PROCESS: unknown syscall 999 returned ");
    print_int((int64_t)unknown);
    print_line("");
    if (unknown != -ENOSYS) {
        print_line("PROCESS: an unknown syscall did not return -ENOSYS");
        return 1;
    }

    print("PROCESS: exiting with status ");
    print_int(EXIT_STATUS);
    print_line("");
    return EXIT_STATUS;
}
