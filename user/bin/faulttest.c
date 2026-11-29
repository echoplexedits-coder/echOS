/*
 * FAULTTEST.ELF — a controlled user-mode fault.
 *
 * Everything before the fault is ordinary work: read the clock, print a line,
 * open and read a file. Then the program touches an address nothing maps. The
 * kernel must contain that page fault to this process, reclaim its stack, its
 * address space and its descriptors, and keep running everything else.
 *
 * The lines after the fault are a tripwire: if a kernel ever resumed a faulted
 * process, they would appear in the boot log and the boot test would fail.
 */

#include <echos/runtime.h>
#include <echos/unistd.h>

#define UNMAPPED 0x1000

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    uint64_t ticks = getticks();
    print("FAULTTEST: alive at tick ");
    print_uint(ticks);
    print(" in pid ");
    print_int(getpid());
    print_line("");

    /* Open something first: the fault must also release the descriptor. */
    int fd = open("/HELLO.TXT", O_RDONLY);
    if (fd < 0) {
        print_line("FAULTTEST: could not open /HELLO.TXT");
        return 1;
    }
    print("FAULTTEST: holding descriptor ");
    print_int(fd);
    print_line(", faulting now");

    /* Nothing maps this address in this space. */
    volatile uint64_t *pointer = (volatile uint64_t *)(uintptr_t)UNMAPPED;
    *pointer = 0xFA017E5E;

    print_line("FAULTTEST: SURVIVED THE FAULT - containment is broken");
    return 1;
}
