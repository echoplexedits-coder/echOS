/*
 * MKDIR.ELF — create directories.
 *
 * The parent has to exist: EchOS's mkdir is one level at a time, and saying so
 * is better than pretending to implement -p.
 */

#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

int main(int argc, char **argv, char **envp) {
    (void)envp;

    if (argc < 2) {
        print_line("usage: mkdir DIR...");
        return 1;
    }

    int status = 0;
    for (int i = 1; i < argc; i++) {
        if (mkdir(argv[i]) != 0) {
            print("mkdir: ");
            print(argv[i]);
            print(": cannot create, errno ");
            print_int(errno);
            if (errno == ENOENT) {
                print(" (the parent directory does not exist)");
            }
            print_line("");
            status = 1;
        }
    }
    return status;
}
