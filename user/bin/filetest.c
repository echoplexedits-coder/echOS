/*
 * FILETEST.ELF — the file descriptor path, exercised from ring 3.
 *
 * Opens a real file on the mounted FAT32 volume through open()/read()/close(),
 * prints what it read, and then checks the error paths a program actually
 * hits: a path that does not exist, a descriptor that was never opened, and
 * reading past end of file. Every failure is reported with the errno the
 * kernel returned, so a kernel that silently succeeded would be visible in the
 * boot log.
 */

#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define CHUNK 64

int main(int argc, char **argv, char **envp) {
    (void)envp;

    const char *path = (argc > 1) ? argv[1] : "/HELLO.TXT";

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        print("FILETEST: open ");
        print(path);
        print(" failed, errno ");
        print_int(errno);
        print("\n");
        return 1;
    }

    print("FILETEST: opened ");
    print(path);
    print_line("");

    char buffer[CHUNK + 1];
    uint64_t total = 0;
    for (;;) {
        ssize_t bytes = read(fd, buffer, CHUNK);
        if (bytes < 0) {
            print("FILETEST: read failed, errno ");
            print_int(errno);
            print_line("");
            close(fd);
            return 1;
        }
        if (bytes == 0) {
            break; /* end of file */
        }
        buffer[bytes] = '\0';
        total += (uint64_t)bytes;
        print("FILETEST: read ");
        print(buffer);
        if (buffer[bytes - 1] != '\n') {
            print_line("");
        }
    }

    print("FILETEST: total bytes ");
    print_uint(total);
    print_line("");

    if (close(fd) != 0) {
        print("FILETEST: close failed, errno ");
        print_int(errno);
        print_line("");
        return 1;
    }

    /* Reading a closed descriptor must fail, not return data. */
    if (read(fd, buffer, CHUNK) >= 0) {
        print_line("FILETEST: read of a closed descriptor succeeded");
        return 1;
    }
    print("FILETEST: read of the closed descriptor failed, errno ");
    print_int(errno);
    print_line("");

    /* A path that does not exist. */
    int missing = open("/BIN/NOSUCH.ELF", O_RDONLY);
    if (missing >= 0) {
        print_line("FILETEST: opening a missing path succeeded");
        close(missing);
        return 1;
    }
    print("FILETEST: missing path failed, errno ");
    print_int(errno);
    print_line("");

    /* The filesystem is read-only: opening for writing must be refused. */
    int write_attempt = open(path, 1);
    if (write_attempt >= 0) {
        print_line("FILETEST: opening for write succeeded on a read-only fs");
        close(write_attempt);
        return 1;
    }
    print("FILETEST: read-only open refused, errno ");
    print_int(errno);
    print_line("");

    return 0;
}
