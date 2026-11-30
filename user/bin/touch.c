/*
 * TOUCH.ELF — create a file if it does not exist.
 *
 * EchOS keeps no timestamps (there is no wall clock), so an existing file is
 * left exactly as it is; that is the honest version of what touch means here.
 */

#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

int main(int argc, char **argv, char **envp) {
    (void)envp;

    if (argc < 2) {
        print_line("usage: touch FILE...");
        return 1;
    }

    int status = 0;
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], O_WRONLY | O_CREAT);
        if (fd < 0) {
            print("touch: ");
            print(argv[i]);
            print(": cannot create, errno ");
            print_int(errno);
            print_line("");
            status = 1;
            continue;
        }
        close(fd);
    }
    return status;
}
