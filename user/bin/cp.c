/*
 * CP.ELF — copy one file's contents to another.
 *
 * The buffer is one syscall-sized page, so a large file is copied in bounded
 * chunks and a short write is resumed instead of being treated as an error.
 * A partial copy is removed on failure: leaving a truncated file under the
 * destination name would look like a successful copy that lost data.
 */

#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define CP_CHUNK 4096

static int copy_file(const char *source, const char *target) {
    int input = open(source, O_RDONLY);
    if (input < 0) {
        print("cp: ");
        print(source);
        print(": cannot open, errno ");
        print_int(errno);
        print_line("");
        return 1;
    }

    int output = open(target, O_WRONLY | O_CREAT | O_TRUNC);
    if (output < 0) {
        print("cp: ");
        print(target);
        print(": cannot create, errno ");
        print_int(errno);
        print_line("");
        close(input);
        return 1;
    }

    static char buffer[CP_CHUNK];
    int status = 0;
    for (;;) {
        ssize_t got = read(input, buffer, sizeof(buffer));
        if (got < 0) {
            print("cp: ");
            print(source);
            print(": read failed, errno ");
            print_int(errno);
            print_line("");
            status = 1;
            break;
        }
        if (got == 0) {
            break;
        }

        int done = 0;
        while (done < got) {
            ssize_t wrote = write(output, buffer + done, (size_t)(got - done));
            if (wrote <= 0) {
                print("cp: ");
                print(target);
                print(": write failed, errno ");
                print_int(errno);
                print_line("");
                status = 1;
                break;
            }
            done += (int)wrote;
        }
        if (status != 0) {
            break;
        }
    }

    close(input);
    if (close(output) != 0 && status == 0) {
        print("cp: ");
        print(target);
        print(": close failed, errno ");
        print_int(errno);
        print_line("");
        status = 1;
    }
    if (status != 0) {
        (void)unlink(target);
    }
    return status;
}

int main(int argc, char **argv, char **envp) {
    (void)envp;

    if (argc != 3) {
        print_line("usage: cp SOURCE TARGET");
        return 1;
    }
    return copy_file(argv[1], argv[2]);
}
