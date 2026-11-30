/*
 * PERSIST.ELF — prove that a write survives a full QEMU shutdown.
 *
 *   persist write   creates three files with known contents and exits.
 *   persist check   opens the same three files after a reboot and compares
 *                   every byte, failing if a size or a byte differs.
 *
 * The two phases never run in the same boot: scripts/test-persist.sh powers
 * QEMU off between them and attaches the very same disk image, and it also
 * reads the files from the host with mtools, so a kernel that only pretended
 * to write would be caught even if this program agreed with itself.
 */

#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define CHUNK 4096
#define BIN_BYTES 9000u /* several clusters even with 4 KiB clusters */

static const char text_content[] =
    "EchOS persisted this file across a full QEMU shutdown.\n";
static const char nested_content[] = "nested and persisted\n";

static char buffer[CHUNK];

static unsigned char bin_byte(uint64_t index) {
    return (unsigned char)((index * 31u + 7u) & 0xFFu);
}

static int fail(const char *what, int value) {
    print("PERSIST: FAIL ");
    print(what);
    print(" (errno ");
    print_int(value);
    print_line(")");
    return 1;
}

static int write_text(const char *path, const char *text, size_t length) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        return fail(path, errno);
    }
    if (write(fd, text, length) != (ssize_t)length) {
        close(fd);
        return fail(path, errno);
    }
    if (close(fd) != 0) {
        return fail(path, errno);
    }
    return 0;
}

static int check_text(const char *path, const char *text, size_t length) {
    struct echos_stat info;
    if (stat(path, &info) != 0 || info.type != ECHOS_STAT_FILE) {
        return fail(path, errno);
    }
    if (info.size != length) {
        print("PERSIST: FAIL ");
        print(path);
        print(" has size ");
        print_uint(info.size);
        print(", expected ");
        print_uint(length);
        print_line("");
        return 1;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return fail(path, errno);
    }
    if (read(fd, buffer, length) != (ssize_t)length ||
        memcmp(buffer, text, length) != 0) {
        close(fd);
        return fail(path, 0);
    }
    close(fd);
    print("PERSIST: verified ");
    print(path);
    print(" (");
    print_uint(length);
    print_line(" bytes)");
    return 0;
}

static int write_binary(void) {
    int fd = open("/PERSIST.BIN", O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        return fail("/PERSIST.BIN", errno);
    }
    uint64_t done = 0;
    while (done < BIN_BYTES) {
        size_t piece = BIN_BYTES - done;
        if (piece > CHUNK) {
            piece = CHUNK;
        }
        for (size_t i = 0; i < piece; i++) {
            buffer[i] = (char)bin_byte(done + i);
        }
        if (write(fd, buffer, piece) != (ssize_t)piece) {
            close(fd);
            return fail("/PERSIST.BIN", errno);
        }
        done += piece;
    }
    if (close(fd) != 0) {
        return fail("/PERSIST.BIN", errno);
    }
    return 0;
}

static int check_binary(void) {
    struct echos_stat info;
    if (stat("/PERSIST.BIN", &info) != 0 || info.size != BIN_BYTES) {
        return fail("/PERSIST.BIN size", errno);
    }
    int fd = open("/PERSIST.BIN", O_RDONLY);
    if (fd < 0) {
        return fail("/PERSIST.BIN", errno);
    }
    uint64_t done = 0;
    while (done < BIN_BYTES) {
        size_t piece = BIN_BYTES - done;
        if (piece > CHUNK) {
            piece = CHUNK;
        }
        if (read(fd, buffer, piece) != (ssize_t)piece) {
            close(fd);
            return fail("/PERSIST.BIN read", 0);
        }
        for (size_t i = 0; i < piece; i++) {
            if ((unsigned char)buffer[i] != bin_byte(done + i)) {
                close(fd);
                return fail("/PERSIST.BIN content", 0);
            }
        }
        done += piece;
    }
    close(fd);
    print("PERSIST: verified /PERSIST.BIN (");
    print_uint(BIN_BYTES);
    print_line(" bytes)");
    return 0;
}

int main(int argc, char **argv, char **envp) {
    (void)envp;

    const char *phase = (argc > 1) ? argv[1] : "check";
    size_t text_length = sizeof(text_content) - 1;
    size_t nested_length = sizeof(nested_content) - 1;

    if (strcmp(phase, "write") == 0) {
        if (write_text("/PERSIST.TXT", text_content, text_length) != 0 ||
            write_binary() != 0) {
            return 1;
        }
        if (mkdir("/PERSIST.DIR") != 0) {
            return fail("mkdir /PERSIST.DIR", errno);
        }
        if (write_text("/PERSIST.DIR/NESTED.TXT", nested_content,
                       nested_length) != 0) {
            return 1;
        }
        /* Ask the storage stack to flush before the machine goes down. */
        if (sync() != 0) {
            return fail("sync", errno);
        }
        print("PERSIST: wrote /PERSIST.TXT, /PERSIST.BIN and "
              "/PERSIST.DIR/NESTED.TXT\n");
        print_line("PERSIST: write phase complete");
        return 0;
    }

    if (strcmp(phase, "check") != 0) {
        print_line("usage: persist [write|check]");
        return 1;
    }

    if (check_text("/PERSIST.TXT", text_content, text_length) != 0 ||
        check_binary() != 0 ||
        check_text("/PERSIST.DIR/NESTED.TXT", nested_content,
                   nested_length) != 0) {
        return 1;
    }
    print_line("PERSIST: check phase passed");
    return 0;
}
