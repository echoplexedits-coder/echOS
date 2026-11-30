/*
 * MV.ELF — rename a file or directory.
 *
 * EchOS renames inside one directory, atomically as far as the filesystem is
 * concerned: the new entry is written before the old one is removed and the
 * cluster chain is never reallocated. Moving between directories would need a
 * copy and a delete, which cannot be atomic and is not what mv promises here,
 * so the kernel refuses it with EXDEV and this program says so plainly.
 */

#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

int main(int argc, char **argv, char **envp) {
    (void)envp;

    if (argc != 3) {
        print_line("usage: mv SOURCE TARGET");
        return 1;
    }

    if (rename(argv[1], argv[2]) == 0) {
        return 0;
    }

    print("mv: ");
    print(argv[1]);
    print(" -> ");
    print(argv[2]);
    print(": cannot rename, errno ");
    print_int(errno);
    if (errno == EXDEV) {
        print(" (only a rename within one directory is supported)");
    } else if (errno == EEXIST) {
        print(" (the target already exists)");
    }
    print_line("");
    return 1;
}
