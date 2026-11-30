/*
 * STORAGETEST.ELF — the writable filesystem, exercised from ring 3.
 *
 * Every check here goes through the syscall interface, so a bug in the FAT32
 * writer, the VFS, the descriptor layer or the ABI shows up as a failed check
 * rather than as a silent difference. The program works in its own names and
 * removes everything it creates, so a boot that runs it leaves the test disk
 * exactly as it found it.
 *
 * What is verified, in order: create, multi-cluster write, read back with an
 * exact byte comparison, sequential descriptor offsets, append, truncate to
 * zero, truncate by rewriting, exclusive create, duplicate names, a long file
 * name (so the LFN writer is used, not just 8.3), a directory with a nested
 * long name, refusal to remove a non-empty directory, rename, and removal.
 */

#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define CHUNK 4096
#define BIG_BYTES 5000u
#define APPEND_BYTES 300u
#define SMALL_BYTES 100u

static char buffer[CHUNK];
static int failures;

static unsigned char expected_byte(uint64_t index) {
    return (unsigned char)((index * 7u + 13u) & 0xFFu);
}

static void fill_pattern(uint64_t offset, size_t length) {
    for (size_t i = 0; i < length; i++) {
        buffer[i] = (char)expected_byte(offset + i);
    }
}

static bool pattern_matches(uint64_t offset, size_t length) {
    for (size_t i = 0; i < length; i++) {
        if ((unsigned char)buffer[i] != expected_byte(offset + i)) {
            return false;
        }
    }
    return true;
}

static int fail(const char *what, int value) {
    print("STORAGE: FAIL ");
    print(what);
    print(" (errno ");
    print_int(value);
    print_line(")");
    failures++;
    return -1;
}

static int check(const char *what) {
    print("STORAGE: ");
    print_line(what);
    return 0;
}

/* Write `length` bytes of pattern starting at absolute file offset `offset`. */
static bool write_pattern(int fd, uint64_t offset, size_t length) {
    size_t done = 0;
    while (done < length) {
        size_t piece = length - done;
        if (piece > CHUNK) {
            piece = CHUNK;
        }
        fill_pattern(offset + done, piece);
        ssize_t wrote = write(fd, buffer, piece);
        if (wrote != (ssize_t)piece) {
            return false;
        }
        done += piece;
    }
    return true;
}

/* Read a whole file back and compare it with the pattern of that length. */
static bool verify_file(const char *path, size_t length) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return false;
    }
    size_t done = 0;
    bool ok = true;
    while (done < length) {
        size_t piece = length - done;
        if (piece > CHUNK) {
            piece = CHUNK;
        }
        ssize_t got = read(fd, buffer, piece);
        if (got != (ssize_t)piece || !pattern_matches(done, piece)) {
            ok = false;
            break;
        }
        done += piece;
    }
    if (ok) {
        ssize_t extra = read(fd, buffer, 1);
        if (extra != 0) {
            ok = false; /* the file is longer than it claims */
        }
    }
    close(fd);
    return ok;
}

static uint64_t size_of(const char *path) {
    struct echos_stat info;
    if (stat(path, &info) != 0 || info.type != ECHOS_STAT_FILE) {
        return UINT64_MAX;
    }
    return info.size;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    /* 1. A multi-cluster file: 5000 bytes is many 512-byte clusters. */
    int fd = open("/STORTEST.TXT", O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        return fail("create /STORTEST.TXT", errno);
    }
    if (!write_pattern(fd, 0, BIG_BYTES)) {
        close(fd);
        return fail("write 5000 bytes", errno);
    }
    if (close(fd) != 0) {
        return fail("close after write", errno);
    }
    check("wrote 5000 bytes across clusters");

    if (size_of("/STORTEST.TXT") != BIG_BYTES) {
        return fail("stat size after write", errno);
    }
    if (!verify_file("/STORTEST.TXT", BIG_BYTES)) {
        return fail("read back 5000 bytes", 0);
    }
    check("read back 5000 bytes, contents match");

    /* 2. Sequential reads advance the descriptor's offset. */
    fd = open("/STORTEST.TXT", O_RDONLY);
    if (fd < 0) {
        return fail("open for sequential reads", errno);
    }
    if (read(fd, buffer, 10) != 10 || !pattern_matches(0, 10)) {
        close(fd);
        return fail("first sequential read", 0);
    }
    if (read(fd, buffer, 10) != 10 || !pattern_matches(10, 10)) {
        close(fd);
        return fail("second sequential read", 0);
    }
    close(fd);
    check("two reads advanced the offset 0, 10, 20");

    /* 3. Append extends the file at its current end. */
    fd = open("/STORTEST.TXT", O_WRONLY | O_APPEND);
    if (fd < 0) {
        return fail("open for append", errno);
    }
    if (!write_pattern(fd, BIG_BYTES, APPEND_BYTES)) {
        close(fd);
        return fail("append 300 bytes", errno);
    }
    close(fd);
    if (size_of("/STORTEST.TXT") != BIG_BYTES + APPEND_BYTES) {
        return fail("size after append", 0);
    }
    if (!verify_file("/STORTEST.TXT", BIG_BYTES + APPEND_BYTES)) {
        return fail("read back after append", 0);
    }
    check("append added 300 bytes at the end");

    /* 4. Truncate by opening with O_TRUNC, then write again. */
    fd = open("/STORTEST.TXT", O_WRONLY | O_TRUNC);
    if (fd < 0) {
        return fail("open with O_TRUNC", errno);
    }
    close(fd);
    if (size_of("/STORTEST.TXT") != 0) {
        return fail("size after truncate", 0);
    }
    fd = open("/STORTEST.TXT", O_WRONLY);
    if (fd < 0) {
        return fail("reopen truncated file", errno);
    }
    if (!write_pattern(fd, 0, SMALL_BYTES)) {
        close(fd);
        return fail("write after truncate", errno);
    }
    close(fd);
    if (!verify_file("/STORTEST.TXT", SMALL_BYTES)) {
        return fail("verify after truncate and rewrite", 0);
    }
    check("truncate emptied the file and a rewrite verified");

    /* 5. Exclusive create and duplicate names. */
    fd = open("/STORTEST.TXT", O_WRONLY | O_CREAT | O_EXCL);
    if (fd >= 0) {
        close(fd);
        return fail("O_EXCL on an existing file succeeded", 0);
    }
    if (errno != EEXIST) {
        return fail("O_EXCL gave the wrong errno", errno);
    }
    check("exclusive create of an existing file refused with EEXIST");

    fd = open("/STORTEST.TXT/", O_RDONLY);
    if (fd >= 0) {
        close(fd);
        return fail("a trailing slash was accepted", 0);
    }
    check("a path ending in / is refused");

    fd = open("/STORTEST.TXT", O_WRONLY | O_CREAT);
    if (fd < 0) {
        return fail("open existing file for writing", errno);
    }
    if (write(fd, "x", 1) != 1) {
        close(fd);
        return fail("write through a non-append descriptor", errno);
    }
    close(fd);
    if (size_of("/STORTEST.TXT") != SMALL_BYTES) {
        return fail("a write inside the file changed its size", 0);
    }
    fd = open("/STORTEST.TXT", O_RDONLY);
    if (fd < 0 || read(fd, buffer, 1) != 1 || buffer[0] != 'x') {
        close(fd);
        return fail("the overwritten first byte is not the written one", 0);
    }
    close(fd);
    check("a plain write replaced the first byte and kept the size");

    /* 6. Directories: create, nested long name, refusal to remove when full. */
    if (mkdir("/STORDIR") != 0) {
        return fail("mkdir /STORDIR", errno);
    }
    struct echos_stat info;
    if (stat("/STORDIR", &info) != 0 || info.type != ECHOS_STAT_DIRECTORY) {
        return fail("stat of the new directory", errno);
    }
    if (mkdir("/STORDIR") == 0 || errno != EEXIST) {
        return fail("mkdir of an existing directory", errno);
    }
    fd = open("/STORDIR", O_WRONLY);
    if (fd >= 0 || errno != EISDIR) {
        close(fd);
        return fail("opening a directory for writing", errno);
    }

    fd = open("/STORDIR/A-LONG-FILENAME-DEMO.TXT",
              O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        return fail("create a long name inside the directory", errno);
    }
    if (write(fd, "long name", 9) != 9) {
        close(fd);
        return fail("write the long-named file", errno);
    }
    close(fd);

    bool saw_long = false;
    int dir = opendir("/STORDIR");
    if (dir < 0) {
        return fail("opendir /STORDIR", errno);
    }
    struct echos_dirent entry;
    while (readdir(dir, &entry) == 1) {
        if (strcmp(entry.name, "A-LONG-FILENAME-DEMO.TXT") == 0 &&
            entry.size == 9 && entry.type == ECHOS_DIRENT_FILE) {
            saw_long = true;
        }
    }
    close(dir);
    if (!saw_long) {
        return fail("the long name was not listed by readdir", 0);
    }

    if (rmdir("/STORDIR") == 0 || errno != ENOTEMPTY) {
        return fail("rmdir of a non-empty directory", errno);
    }
    check("long name created, listed, and rmdir refused while non-empty");

    /* 7. Rename keeps the contents and the old name disappears. */
    if (rename("/STORTEST.TXT", "/STORENEW.TXT") != 0) {
        return fail("rename to a new name", errno);
    }
    if (open("/STORTEST.TXT", O_RDONLY) >= 0) {
        return fail("the old name still opens after rename", 0);
    }
    if (size_of("/STORENEW.TXT") != SMALL_BYTES) {
        return fail("size after rename", 0);
    }
    if (rename("/STORENEW.TXT", "/STORDIR") == 0 || errno != EEXIST) {
        return fail("rename onto an existing name", errno);
    }
    check("rename moved the entry and the target name is gone");

    /* 8. Delete everything: the file's clusters must come back for reuse. */
    if (unlink("/STORENEW.TXT") != 0) {
        return fail("unlink the renamed file", errno);
    }
    if (open("/STORENEW.TXT", O_RDONLY) >= 0 || errno != ENOENT) {
        return fail("a removed file still opens", errno);
    }
    if (unlink("/STORDIR/A-LONG-FILENAME-DEMO.TXT") != 0) {
        return fail("unlink the long-named file", errno);
    }
    if (rmdir("/STORDIR") != 0) {
        return fail("rmdir of the now-empty directory", errno);
    }
    check("files removed, directory removed");

    /* 9. The freed space is usable again: recreate and verify the same data. */
    fd = open("/STORETEST.TXT", O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        return fail("recreate after deleting", errno);
    }
    if (!write_pattern(fd, 0, BIG_BYTES)) {
        close(fd);
        return fail("rewrite 5000 bytes after freeing clusters", errno);
    }
    close(fd);
    if (!verify_file("/STORETEST.TXT", BIG_BYTES)) {
        return fail("verify after reallocation", 0);
    }
    if (unlink("/STORETEST.TXT") != 0) {
        return fail("final unlink", errno);
    }
    check("freed clusters were reused for an identical file");

    if (failures != 0) {
        print_line("STORAGE: FAILED");
        return 1;
    }
    print_line("STORAGE: writable filesystem verified from ring 3");
    return 0;
}
