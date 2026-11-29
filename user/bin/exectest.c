/*
 * EXECTEST.ELF — exec() success and failure.
 *
 * Failure paths run in the calling process, because the contract is that a
 * failed exec leaves the current image running: a missing file, a directory, a
 * file that is not an ELF, and a path that is not absolute are all tried here
 * and must come back with the documented errno.
 *
 * Success paths run in children: HELLO, ARGVTEST (with its arguments), and the
 * program itself in "pid-check" mode, which proves exec keeps the pid and the
 * parent exactly as they were. The final success test replaces a child with
 * this same executable and checks the status the parent collected.
 */
#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

static int fail(const char *message) {
    printf("EXECTEST: FAILED - %s\n", message);
    return 1;
}

/* Small unsigned decimal formatter, so a pid can be passed through argv. */
static void format_uint(uint64_t value, char *out) {
    char digits[24];
    size_t count = 0;
    do {
        digits[count++] = (char)('0' + (value % 10));
        value /= 10;
    } while (value != 0);
    size_t at = 0;
    while (count > 0) {
        out[at++] = digits[--count];
    }
    out[at] = '\0';
}

static bool parse_uint(const char *text, uint64_t *out) {
    uint64_t value = 0;
    if (*text == '\0') {
        return false;
    }
    for (const char *at = text; *at != '\0'; at++) {
        if (*at < '0' || *at > '9') {
            return false;
        }
        value = value * 10 + (uint64_t)(*at - '0');
    }
    *out = value;
    return true;
}

/* Expect execv() to fail with `expected` and the current image to survive. */
static int expect_failure(const char *path, int expected_errno) {
    char *argv[] = {(char *)path, NULL};
    execv(path, argv);
    if (errno != expected_errno) {
        printf("EXECTEST: %s failed with errno %d, expected %d\n", path, errno,
               expected_errno);
        return 1;
    }
    printf("EXECTEST: exec %s refused with errno %d, still running\n", path,
           errno);
    return 0;
}

/* Fork, exec `path`, wait, and require `expected_status`. */
static int run_child(const char *path, char *const argv[]) {
    int pid = fork();
    if (pid < 0) {
        return fail("fork failed");
    }
    if (pid == 0) {
        execv(path, argv);
        printf("EXECTEST: child could not exec %s (errno %d)\n", path, errno);
        exit(126);
    }
    uint64_t status = 0;
    int collected = waitpid(pid, &status);
    if (collected != pid) {
        return fail("waitpid returned the wrong pid");
    }
    if (status != 0) {
        printf("EXECTEST: child %s exited with status %u\n", path,
               (unsigned)status);
        return 1;
    }
    printf("EXECTEST: %s ran as pid %u, exit 0\n", path, (unsigned)collected);
    return 0;
}

int main(int argc, char **argv, char **envp) {
    (void)envp;

    /*
     * Mode used by our own success test: the exec'd image receives the pid and
     * ppid it had before the exec and refuses to accept a difference.
     */
    if (argc >= 4 && strcmp(argv[1], "pid-check") == 0) {
        uint64_t expected_pid = 0;
        uint64_t expected_ppid = 0;
        if (!parse_uint(argv[2], &expected_pid) ||
            !parse_uint(argv[3], &expected_ppid)) {
            print_line("EXECTEST: pid-check arguments are not numbers");
            return 1;
        }
        if ((uint64_t)getpid() != expected_pid) {
            printf("EXECTEST: exec changed the pid %u -> %u\n",
                   (unsigned)expected_pid, (unsigned)getpid());
            return 1;
        }
        if ((uint64_t)getppid() != expected_ppid) {
            printf("EXECTEST: exec changed the ppid %u -> %u\n",
                   (unsigned)expected_ppid, (unsigned)getppid());
            return 1;
        }
        printf("EXECTEST: exec kept pid %u and ppid %u\n",
               (unsigned)expected_pid, (unsigned)expected_ppid);
        return 0;
    }

    printf("EXECTEST: running as pid %u\n", (unsigned)getpid());

    if (expect_failure("/BIN/MISSING.ELF", ENOENT) != 0) {
        return 1;
    }
    if (expect_failure("/BIN", EISDIR) != 0) {
        return 1;
    }
    if (expect_failure("/BIN/NOTELF.TXT", ENOEXEC) != 0) {
        return 1;
    }
    if (expect_failure("HELLO.ELF", EINVAL) != 0) {
        return 1;
    }

    char *hello_argv[] = {"HELLO.ELF", NULL};
    if (run_child("/BIN/HELLO.ELF", hello_argv) != 0) {
        return 1;
    }

    char *argvtest_argv[] = {"ARGVTEST.ELF", "one", "two", "three", NULL};
    if (run_child("/BIN/ARGVTEST.ELF", argvtest_argv) != 0) {
        return 1;
    }

    /* Exec ourselves in pid-check mode and let the new image verify identity. */
    int pid = fork();
    if (pid < 0) {
        return fail("fork failed before the pid-check exec");
    }
    if (pid == 0) {
        /* The child's identity is the one exec must preserve, so it is the
         * child that formats the expected pid and ppid before replacing its
         * image. */
        char pid_text[24];
        char ppid_text[24];
        format_uint((uint64_t)getpid(), pid_text);
        format_uint((uint64_t)getppid(), ppid_text);
        char *check_argv[] = {"EXECTEST.ELF", "pid-check", pid_text, ppid_text,
                              NULL};
        execv("/BIN/EXECTEST.ELF", check_argv);
        printf("EXECTEST: pid-check exec failed, errno %d\n", errno);
        exit(126);
    }
    uint64_t status = 0;
    if (waitpid(pid, &status) != pid) {
        return fail("waitpid failed for the pid-check child");
    }
    if (status != 0) {
        printf("EXECTEST: pid-check child exited with status %u\n",
               (unsigned)status);
        return 1;
    }

    /* A missing program in a child: the child reports the error and exits. */
    int missing = fork();
    if (missing < 0) {
        return fail("fork failed before the missing-program test");
    }
    if (missing == 0) {
        char *missing_argv[] = {"MISSING.ELF", NULL};
        execv("/BIN/MISSING.ELF", missing_argv);
        if (errno != ENOENT) {
            exit(125);
        }
        exit(127);
    }
    if (waitpid(missing, &status) != missing) {
        return fail("waitpid failed for the missing-program child");
    }
    if (status != 127) {
        printf("EXECTEST: missing-program child exited %u, expected 127\n",
               (unsigned)status);
        return 1;
    }

    print_line("EXECTEST: exec is transactional, keeps identity, and reports "
               "every failure");
    return 0;
}
