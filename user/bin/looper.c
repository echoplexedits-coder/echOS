/*
 * LOOPER.ELF — a long-running ring 3 process for job-control tests.
 *
 * SPINNER finishes in twenty ticks, which is too short to foreground, stop and
 * continue. This program announces itself once and then stays in ring 3 until a
 * signal takes it down or stops it, so `looper &`, `fg`, ^Z, `bg` and ^C have
 * something to act on.
 *
 * It yields between short busy loops rather than spinning flat out: the test
 * needs the process to stay alive, not to starve the shell that is driving it.
 */
#include <echos/runtime.h>
#include <echos/unistd.h>

static void burn(void) {
    for (volatile uint64_t i = 0; i < 20000; i++) {
    }
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    print_line("LOOPER: running");
    for (;;) {
        burn();
        yield();
        sleep_ticks(1);
    }
}
