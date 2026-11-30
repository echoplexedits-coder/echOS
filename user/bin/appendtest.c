/*
 * APPENDTEST.ELF — O_APPEND must be atomic with respect to descriptors.
 *
 * The defect this program exists to catch: fd_write() used the descriptor's
 * cached node.size to choose an append position. Two descriptors opened
 * O_APPEND before either wrote both saw the same stale size and wrote to the
 * same offset, so one append silently overwrote the other. Every check below
 * compares the *exact byte sequence* read back, not just the final size,
 * because a collision usually leaves the size plausible and the contents
 * wrong.
 *
 * The kernel is single-CPU and never preempts a syscall, so the test cannot
 * create true simultaneity from ring 3. The multiple-descriptors-before-any-
 * write case is the one that reproduces the stale-size bug deterministically,
 * and it is checked here on its own.
 */

#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define MAX_EXPECTED 16384u
#define CHUNK 512u

static char expected[MAX_EXPECTED];
static char scratch[CHUNK];
static int failures;

static int fail(const char *what, int value) {
    print("APPEND: FAIL ");
    print(what);
    print(" (errno ");
    print_int(value);
    print_line(")");
    failures++;
    return -1;
}

static int check(const char *what) {
    print("APPEND: ");
    print_line(what);
    return 0;
}

/* Deterministic, position-dependent byte so a misplaced write is visible. */
static unsigned char pattern(uint64_t index, unsigned char seed) {
    return (unsigned char)((index * 37u + seed) & 0xFFu);
}

static void fill(uint64_t offset, size_t length, unsigned char seed) {
    for (size_t i = 0; i < length; i++) {
        expected[offset + i] = (char)pattern(offset + i, seed);
    }
}

static int write_all(int fd, uint64_t offset, size_t length,
                     unsigned char seed) {
    size_t done = 0;
    while (done < length) {
        size_t piece = length - done;
        if (piece > CHUNK) {
            piece = CHUNK;
        }
        for (size_t i = 0; i < piece; i++) {
            scratch[i] = (char)pattern(offset + done + i, seed);
        }
        ssize_t wrote = write(fd, scratch, piece);
        if (wrote != (ssize_t)piece) {
            return -1;
        }
        done += piece;
    }
    return 0;
}

/* Compare the whole file against `expected[0..length)`, and prove it ends. */
static int verify(const char *path, size_t length) {
    struct echos_stat info;
    if (stat(path, &info) != 0 || info.type != ECHOS_STAT_FILE) {
        return fail("stat", errno);
    }
    if (info.size != length) {
        print("APPEND: FAIL size ");
        print_uint(info.size);
        print(" != ");
        print_uint(length);
        print_line("");
        return fail("size mismatch", 0);
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return fail("open for verify", errno);
    }
    size_t done = 0;
    while (done < length) {
        size_t piece = length - done;
        if (piece > CHUNK) {
            piece = CHUNK;
        }
        if (read(fd, scratch, piece) != (ssize_t)piece ||
            memcmp(scratch, expected + done, piece) != 0) {
            close(fd);
            return fail("content mismatch", 0);
        }
        done += piece;
    }
    if (read(fd, scratch, 1) != 0) {
        close(fd);
        return fail("file is longer than expected", 0);
    }
    close(fd);
    return 0;
}

static void remove_if_present(const char *path) {
    if (unlink(path) != 0) {
        /* ENOENT is the normal case; anything else is reported by verify(). */
    }
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    const char *path = "/APPEND.TXT";
    remove_if_present(path);

    /* 1. Append to an empty file through one descriptor. */
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        return fail("create empty file", errno);
    }
    close(fd);

    fd = open(path, O_WRONLY | O_APPEND);
    if (fd < 0) {
        return fail("open empty file for append", errno);
    }
    fill(0, 300, 0x11);
    if (write_all(fd, 0, 300, 0x11) != 0) {
        close(fd);
        return fail("append 300 to empty file", errno);
    }
    close(fd);
    if (verify(path, 300) != 0) {
        return 1;
    }
    check("append to an empty file stored 300 bytes");

    /* 2. Two descriptors opened before either writes.
     *
     * This is the regression case. With the old cached-size append both
     * descriptors write at offset 0; the checksum of the contents fails even
     * though the size may look plausible. */
    fd = open(path, O_WRONLY | O_TRUNC);
    if (fd < 0) {
        return fail("truncate before two-descriptor test", errno);
    }
    close(fd);

    int first = open(path, O_WRONLY | O_APPEND);
    int second = open(path, O_WRONLY | O_APPEND);
    if (first < 0 || second < 0) {
        return fail("open two append descriptors", errno);
    }
    fill(0, 1200, 0x21);
    if (write_all(first, 0, 1200, 0x21) != 0) {
        close(first);
        close(second);
        return fail("first descriptor append", errno);
    }
    fill(1200, 1200, 0x42);
    if (write_all(second, 1200, 1200, 0x42) != 0) {
        close(first);
        close(second);
        return fail("second descriptor append", errno);
    }
    fill(2400, 200, 0x21);
    if (write_all(first, 2400, 200, 0x21) != 0) {
        close(first);
        close(second);
        return fail("third append through first descriptor", errno);
    }
    close(first);
    close(second);
    if (verify(path, 2600) != 0) {
        return 1;
    }
    check("two descriptors opened before writing both appended in order");

    /* 3. Append to a multi-cluster file (the test volume uses 4 KiB
     *    clusters, so 8000 bytes spans several). */
    fd = open(path, O_WRONLY | O_TRUNC);
    if (fd < 0) {
        return fail("truncate for multi-cluster test", errno);
    }
    fill(0, 4000, 0x33);
    if (write_all(fd, 0, 4000, 0x33) != 0) {
        close(fd);
        return fail("write base 4000 bytes", errno);
    }
    close(fd);

    fd = open(path, O_WRONLY | O_APPEND);
    if (fd < 0) {
        return fail("open multi-cluster file for append", errno);
    }
    fill(4000, 4000, 0x55);
    if (write_all(fd, 4000, 4000, 0x55) != 0) {
        close(fd);
        return fail("append 4000 bytes across clusters", errno);
    }
    close(fd);
    if (verify(path, 8000) != 0) {
        return 1;
    }
    check("append extended a multi-cluster file to 8000 bytes");

    /* 4. Append after truncation, then after reopening. */
    fd = open(path, O_WRONLY | O_TRUNC);
    if (fd < 0) {
        return fail("truncate before append-after-truncation", errno);
    }
    close(fd);
    fd = open(path, O_WRONLY | O_APPEND);
    if (fd < 0) {
        return fail("open after truncation", errno);
    }
    fill(0, 500, 0x66);
    if (write_all(fd, 0, 500, 0x66) != 0) {
        close(fd);
        return fail("append after truncation", errno);
    }
    close(fd);
    if (verify(path, 500) != 0) {
        return 1;
    }

    fd = open(path, O_WRONLY | O_APPEND);
    if (fd < 0) {
        return fail("reopen for append", errno);
    }
    fill(500, 500, 0x77);
    if (write_all(fd, 500, 500, 0x77) != 0) {
        close(fd);
        return fail("append after reopen", errno);
    }
    close(fd);
    if (verify(path, 1000) != 0) {
        return 1;
    }
    check("append after truncation and after reopening both verified");

    /* 5. A failed write must not disturb a later append. */
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        return fail("open read-only descriptor", errno);
    }
    if (write(fd, "x", 1) >= 0 || errno != EBADF) {
        close(fd);
        return fail("a write through a read-only descriptor was accepted",
                    errno);
    }
    close(fd);

    fd = open(path, O_WRONLY | O_APPEND);
    if (fd < 0) {
        return fail("open append after failed write", errno);
    }
    fill(1000, 400, 0x88);
    if (write_all(fd, 1000, 400, 0x88) != 0) {
        close(fd);
        return fail("append after a failed write", errno);
    }
    close(fd);
    if (verify(path, 1400) != 0) {
        return 1;
    }
    check("append after a failed write still placed bytes at the real end");

    remove_if_present(path);

    if (failures != 0) {
        print_line("APPEND: FAILED");
        return 1;
    }
    print_line("APPEND: atomic append verified from ring 3");
    return 0;
}
