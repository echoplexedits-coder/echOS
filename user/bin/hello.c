/*
 * HELLO.ELF — the smallest native EchOS program.
 *
 * Proves the whole chain end to end: the kernel found this file on the FAT32
 * volume, validated it as ELF64, built an address space from its PT_LOAD
 * segments, built a stack with argv/envp/auxv, entered ring 3 at its entry
 * point, and serviced a write() and an exit() from it.
 */

#include <echos/runtime.h>
#include <echos/unistd.h>

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    print_line("HELLO: hello from a native EchOS ELF64 program");
    print("HELLO: entered at the ELF entry point, running in ring 3\n");
    return 0;
}
