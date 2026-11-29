/*
 * DIRTEST.ELF — VFS directory enumeration.
 *
 * The test disk holds the root, /BIN, /EMPTY (no entries), /LEVEL1/LEVEL2 with
 * a file in it, and a long-named file. This program opens each of them and
 * checks what comes back: names, types, sizes, end of directory, and the error
 * paths (opening a file as a directory, a missing directory, reading with a
 * file descriptor).
 *
 * Nothing is hardcoded beyond the tree the disk image is built with; the list
 * comes from the filesystem itself.
 */
#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define LISTED 32

static int fail(const char *message) {
    printf("DIRTEST: FAILED - %s\n", message);
    return 1;
}

struct found_entry {
    char name[ECHOS_DIRENT_NAME_MAX];
    uint32_t type;
    uint64_t size;
};

/* Read a whole directory into `out`; returns the count or -1. */
static int list(const char *path, struct found_entry *out, int max) {
    int fd = opendir(path);
    if (fd < 0) {
        printf("DIRTEST: opendir %s failed, errno %d\n", path, errno);
        return -1;
    }
    int count = 0;
    struct echos_dirent entry;
    for (;;) {
        int result = readdir(fd, &entry);
        if (result < 0) {
            close(fd);
            printf("DIRTEST: readdir %s failed, errno %d\n", path, errno);
            return -1;
        }
        if (result == 0) {
            break;
        }
        if (count == max) {
            close(fd);
            return -1; /* more entries than the caller allows */
        }
        /* Copy through a bounded loop; a name must be terminated. */
        int i = 0;
        for (; i < ECHOS_DIRENT_NAME_MAX - 1 && entry.name[i] != '\0'; i++) {
            out[count].name[i] = entry.name[i];
        }
        out[count].name[i] = '\0';
        out[count].type = entry.type;
        out[count].size = entry.size;
        count++;
    }

    /* End of directory must stay end of directory. */
    if (readdir(fd, &entry) != 0) {
        close(fd);
        return -1;
    }
    close(fd);
    return count;
}

static int find(const struct found_entry *entries, int count,
                const char *name) {
    for (int i = 0; i < count; i++) {
        if (strcmp(entries[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    struct found_entry entries[LISTED];

    int count = list("/", entries, LISTED);
    if (count < 0) {
        return fail("the root directory could not be enumerated");
    }
    printf("DIRTEST: root has %d entries\n", count);
    int bin = find(entries, count, "BIN");
    if (bin < 0 || entries[bin].type != ECHOS_DIRENT_DIRECTORY) {
        return fail("/BIN is missing from the root or is not a directory");
    }
    int hello = find(entries, count, "HELLO.TXT");
    if (hello < 0 || entries[hello].type != ECHOS_DIRENT_FILE) {
        return fail("/HELLO.TXT is missing from the root or is not a file");
    }
    if (entries[hello].size == 0) {
        return fail("/HELLO.TXT was reported with size 0");
    }
    if (find(entries, count, "LONG-FILENAME-DEMO.TXT") < 0) {
        return fail("the long file name is missing from the root");
    }
    print_line("DIRTEST: root entries, types, sizes and long names correct");

    count = list("/BIN", entries, LISTED);
    if (count < 0) {
        return fail("/BIN could not be enumerated");
    }
    if (find(entries, count, "SHELL.ELF") < 0) {
        return fail("SHELL.ELF is missing from /BIN");
    }
    if (find(entries, count, "DIRTEST.ELF") < 0) {
        return fail("this program is missing from /BIN");
    }
    printf("DIRTEST: /BIN has %d entries\n", count);

    count = list("/EMPTY", entries, LISTED);
    if (count < 0) {
        return fail("/EMPTY could not be enumerated");
    }
    if (count != 0) {
        printf("DIRTEST: /EMPTY listed %d entries\n", count);
        return fail("an empty directory listed entries");
    }
    print_line("DIRTEST: empty directory lists nothing and stops cleanly");

    count = list("/LEVEL1/LEVEL2", entries, LISTED);
    if (count < 0) {
        return fail("/LEVEL1/LEVEL2 could not be enumerated");
    }
    int deep = find(entries, count, "DEEP.TXT");
    if (deep < 0 || entries[deep].type != ECHOS_DIRENT_FILE) {
        return fail("DEEP.TXT is missing from the nested directory");
    }
    if (entries[deep].size != 27) {
        printf("DIRTEST: DEEP.TXT reported %u bytes, expected 27\n",
               (unsigned)entries[deep].size);
        return fail("the nested file has the wrong size");
    }
    int level1 = list("/LEVEL1", entries, LISTED);
    if (level1 < 0) {
        return fail("/LEVEL1 could not be enumerated");
    }
    printf("DIRTEST: nested directory has DEEP.TXT (%u bytes), /LEVEL1 has %d "
           "entries\n", 27u, level1);

    /* Error paths. */
    if (opendir("/HELLO.TXT") >= 0) {
        return fail("a regular file was opened as a directory");
    }
    if (errno != ENOTDIR) {
        printf("DIRTEST: opendir on a file reported errno %d\n", errno);
        return fail("opening a file as a directory did not report ENOTDIR");
    }
    if (opendir("/NOSUCHDIR") >= 0) {
        return fail("a missing directory was opened");
    }
    if (errno != ENOENT) {
        return fail("opening a missing directory did not report ENOENT");
    }

    int file = open("/HELLO.TXT", O_RDONLY);
    if (file < 0) {
        return fail("could not open /HELLO.TXT");
    }
    struct echos_dirent entry;
    if (readdir(file, &entry) >= 0) {
        return fail("readdir on a file descriptor succeeded");
    }
    if (errno != ENOTDIR) {
        return fail("readdir on a file descriptor did not report ENOTDIR");
    }
    close(file);

    print_line("DIRTEST: enumeration and every error path correct");
    return 0;
}
