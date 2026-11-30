/*
 * RM.ELF — remove files, and empty directories when that is what the name is.
 *
 * unlink() is tried first; a directory answers EISDIR and is then handed to
 * rmdir(), which refuses a non-empty one. Nothing here walks a tree: EchOS has
 * no recursive removal, so `rm DIR` on a populated directory fails visibly
 * instead of deleting more than the user asked for.
 */

#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

int main(int argc, char **argv, char **envp) {
    (void)envp;

    if (argc < 2) {
        print_line("usage: rm FILE...");
        return 1;
    }

    int status = 0;
    for (int i = 1; i < argc; i++) {
        int result = unlink(argv[i]);
        if (result != 0 && errno == EISDIR) {
            result = rmdir(argv[i]);
        }
        if (result == 0) {
            continue;
        }

        print("rm: ");
        print(argv[i]);
        print(": cannot remove, errno ");
        print_int(errno);
        if (errno == ENOTEMPTY) {
            print(" (directory is not empty)");
        }
        print_line("");
        status = 1;
    }
    return status;
}
