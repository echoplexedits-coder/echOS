/*
 * SPINNER.ELF — the ring 3 preemption and address-space isolation probe.
 *
 * The kernel loads this one executable twice and gives the two processes
 * different arguments. Each copy stays in ring 3 for at least SPIN_TICKS
 * ticks, so the timer has to interrupt it at CPL 3, switch to the other
 * process (a different CR3) and come back to the exact instruction it left.
 *
 * Then it prints argv[1]. Both processes print a pointer-identical string from
 * the identical virtual address in the identical executable, and the output
 * differs only because each process's stack lives in its own physical frames.
 * That is the isolation claim, printed by the processes themselves.
 */

#include <echos/runtime.h>
#include <echos/unistd.h>

#define SPIN_TICKS 20

/* Burn cycles without a syscall, so the poll loop is not pure syscall noise. */
static void delay(void) {
    for (volatile uint64_t i = 0; i < 200000; i++) {
    }
}

int main(int argc, char **argv, char **envp) {
    (void)envp;

    uint64_t start = getticks();
    while (getticks() - start < SPIN_TICKS) {
        delay();
    }

    if (argc < 2) {
        print_line("SPINNER: no message argument");
        return 1;
    }

    print(argv[1]);
    return 0;
}
