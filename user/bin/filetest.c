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

    /*
     * The volume is writable (the test disk is a real FAT32 image), so the
     * write path is exercised here rather than asserted to fail: create a
     * scratch file, write a known payload, close it, reopen it read-only and
     * compare every byte, then unlink it and prove the name is really gone.
     *
     * This used to assert that opening for write returned EROFS, which was
     * true when the filesystem was read-only. Once FAT32 gained write support
     * that assertion described the old system, and failing it aborted the whole
     * boot self-test. A round trip is the property that actually matters: the
     * descriptor layer, the VFS and FAT32 must agree about a file the kernel
     * did not create.
     */
    static const char scratch_path[] = "/FILETEST.TMP";
    static const char payload[] = "FILETEST round trip\n";
    const ssize_t payload_length = (ssize_t)(sizeof(payload) - 1);

    int scratch = open(scratch_path, O_CREAT | O_TRUNC | O_WRONLY);
    if (scratch < 0) {
        print("FILETEST: create ");
        print(scratch_path);
        print(" failed, errno ");
        print_int(errno);
        print_line("");
        return 1;
    }

    ssize_t wrote = write(scratch, payload, (size_t)payload_length);
    if (wrote != payload_length) {
        print("FILETEST: write returned ");
        print_int((int)wrote);
        print(" of ");
        print_int((int)payload_length);
        print_line("");
        close(scratch);
        (void)unlink(scratch_path);
        return 1;
    }
    if (close(scratch) != 0) {
        print("FILETEST: close after write failed, errno ");
        print_int(errno);
        print_line("");
        return 1;
    }

    int reread = open(scratch_path, O_RDONLY);
    if (reread < 0) {
        print("FILETEST: reopen failed, errno ");
        print_int(errno);
        print_line("");
        return 1;
    }

    char check[CHUNK + 1];
    ssize_t got = read(reread, check, CHUNK);
    if (got != payload_length) {
        print("FILETEST: read back returned ");
        print_int((int)got);
        print(" of ");
        print_int((int)payload_length);
        print_line("");
        close(reread);
        return 1;
    }
    for (ssize_t i = 0; i < payload_length; i++) {
        if (check[i] != payload[i]) {
            print("FILETEST: byte ");
            print_int((int)i);
            print_line(" differs on read back");
            close(reread);
            return 1;
        }
    }
    close(reread);

    print("FILETEST: wrote and read back ");
    print_int((int)payload_length);
    print_line(" bytes through a created file");

    if (unlink(scratch_path) != 0) {
        print("FILETEST: unlink failed, errno ");
        print_int(errno);
        print_line("");
        return 1;
    }

    /* The name must be gone, and the failure must be ENOENT, not a stale hit. */
    int gone = open(scratch_path, O_RDONLY);
    if (gone >= 0) {
        print_line("FILETEST: the unlinked name still opened");
        close(gone);
        return 1;
    }
    print("FILETEST: unlinked, reopen refused, errno ");
    print_int(errno);
    print_line("");

    return 0;
}
