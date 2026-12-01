/* EchOS — lspci: list PCI devices discovered by the kernel. */

#include <echos/runtime.h>
#include <echos/abi.h>
#include <echos/unistd.h>

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    /* SYS_PCILIST prints all devices to the console. */
    __asm__ volatile(
        "movq %0, %%rax\n\t"
        "int $0x80"
        :
        : "i"(SYS_PCILIST)
        : "rax", "memory"
    );
    return 0;
}
