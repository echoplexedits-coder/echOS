/*
 * ARGVTEST.ELF — the initial process stack, as seen by the program.
 *
 * Prints argc, every argv pointer with its string, the environment the kernel
 * built, and the auxiliary vector entries a static executable cares about.
 * This is the test that would fail if the stack layout, the pointer arrays,
 * the alignment or the auxv terminator were wrong: the program reads all of
 * them through the ABI, not through anything the kernel told it out of band.
 */

#include <echos/runtime.h>
#include <echos/types.h>
#include <echos/unistd.h>

int main(int argc, char **argv, char **envp) {
    print("ARGVTEST: argc = ");
    print_int(argc);
    print_line("");

    for (int i = 0; i < argc; i++) {
        print("ARGVTEST: argv[");
        print_int(i);
        print("] at ");
        print_ptr(argv[i]);
        print(" = ");
        print(argv[i]);
        print_line("");
    }
    if (argv[argc] != NULL) {
        print_line("ARGVTEST: argv is not NULL-terminated");
        return 1;
    }

    int env_count = 0;
    for (char **entry = envp; *entry != NULL; entry++) {
        print("ARGVTEST: env[");
        print_int(env_count);
        print("] = ");
        print(*entry);
        print_line("");
        env_count++;
    }

    static const char *const wanted[] = {"ECHOS", "PATH", "TERM"};
    for (unsigned i = 0; i < sizeof(wanted) / sizeof(wanted[0]); i++) {
        const char *value = getenv(wanted[i]);
        print("ARGVTEST: getenv(\"");
        print(wanted[i]);
        print("\") = ");
        print(value != NULL ? value : "(unset)");
        print_line("");
    }

    /* Auxiliary vector entries the kernel promises for static executables. */
    uint64_t entry = auxv_get(AT_ENTRY, 0);
    print("ARGVTEST: auxv AT_ENTRY = ");
    print_ptr((const void *)(uintptr_t)entry);
    print_line("");

    uint64_t page_size = auxv_get(AT_PAGESZ, 0);
    print("ARGVTEST: auxv AT_PAGESZ = ");
    print_uint(page_size);
    print_line("");

    print("ARGVTEST: auxv AT_PHNUM = ");
    print_uint(auxv_get(AT_PHNUM, 0));
    print(" AT_PHENT = ");
    print_uint(auxv_get(AT_PHENT, 0));
    print_line("");

    if (entry == 0 || page_size != 4096) {
        print_line("ARGVTEST: the auxiliary vector is not what the ABI says");
        return 1;
    }

    print("ARGVTEST: ");
    print_int(env_count);
    print_line(" environment entries, NULL-terminated");
    return 0;
}
