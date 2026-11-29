/*
 * EchOS — C startup for user programs.
 *
 * crt0.S has already recovered argc, argv and envp from the initial stack and
 * aligned it; this is the last step before the program's own code runs. A
 * program that falls off the end of main() exits with its return value rather
 * than running into whatever follows it in memory.
 */

#include <echos/runtime.h>
#include <echos/unistd.h>
#include <echos/types.h>
#include <echos/abi.h>

/*
 * The environment array and the auxiliary vector, kept for getenv() and
 * auxv_get(). crt0.S derived envp from the initial stack; the auxv starts
 * right after the NULL that terminates envp, which is the layout the kernel
 * builds (see documentation/ARCHITECTURE.md).
 */
char **echos_envp;
static uint64_t *echos_auxv;

uint64_t auxv_get(uint64_t type, uint64_t fallback) {
    if (echos_auxv == NULL) {
        return fallback;
    }
    /*
     * The kernel guarantees an AT_NULL terminator. The bound is belt and
     * braces: a program must not run away if the stack it was given is not
     * the one this ABI describes.
     */
    for (uint64_t index = 0; index < 32; index++) {
        uint64_t key = echos_auxv[index * 2];
        if (key == AT_NULL) {
            break;
        }
        if (key == type) {
            return echos_auxv[index * 2 + 1];
        }
    }
    return fallback;
}

__attribute__((noreturn)) void echos_start(int argc, char **argv, char **envp) {
    echos_envp = envp;

    char **after_env = envp;
    while (*after_env != NULL) {
        after_env++;
    }
    echos_auxv = (uint64_t *)(after_env + 1);

    int status = main(argc, argv, envp);
    exit(status);
}
