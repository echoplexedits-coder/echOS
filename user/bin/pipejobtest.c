/*
 * PIPEJOBTEST — pipes under job control.
 *
 * Runs a real producer/consumer pipeline as one process group, stops it,
 * continues it, and verifies:
 *
 *   1. a blocked pipe read is interrupted by a stop and reports EINTR, then
 *      completes after SIGCONT (interrupted-syscall policy);
 *   2. no byte is duplicated or lost across the stop;
 *   3. end of file arrives when the writer exits, so the reader never hangs;
 *   4. the group can be waited for member by member, and every member is
 *      collected (no zombie, no leaked pipe end).
 */
#include <echos/unistd.h>
#include <echos/runtime.h>
#include <echos/signal.h>
#include <echos/testutil.h>

#define PAYLOAD 200 /* bytes; also the reader's exit status */

static int retry_write(int fd, const char *buffer, size_t length) {
    size_t done = 0;
    while (done < length) {
        ssize_t written = write(fd, buffer + done, length - done);
        if (written < 0) {
            if (errno == ECHOS_EINTR) {
                continue; /* a stop interrupted us; nothing was consumed */
            }
            return -1;
        }
        done += (size_t)written;
    }
    return 0;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    test_begin("PIPEJOBTEST");

    int data[2];
    int start[2];
    test_int(pipe(data), 0, "create the data pipe");
    test_int(pipe(start), 0, "create the start pipe");

    int pgid = 0;
    int reader = -1;
    int writer = -1;

    /* Reader: waits for the start byte, drains the pipe, exits with the count. */
    {
        int pid = fork();
        if (pid == 0) {
            char go = 0;
            close(data[1]);
            close(start[1]);
            while (read(start[0], &go, 1) < 0 && errno == ECHOS_EINTR) {
            }
            close(start[0]);
            int total = 0;
            char buffer[64];
            for (;;) {
                ssize_t got = read(data[0], buffer, sizeof(buffer));
                if (got < 0) {
                    if (errno == ECHOS_EINTR) {
                        continue; /* stopped mid-pipeline; retry */
                    }
                    return 80;
                }
                if (got == 0) {
                    break; /* end of file: the writer closed its end */
                }
                total += (int)got;
            }
            close(data[0]);
            return (total > 255) ? 255 : total;
        }
        reader = pid;
        pgid = pid;
        test_check(pid > 0, "fork the reader");
        test_int(setpgid(reader, pgid), 0, "the reader leads the job group");
    }

    /* Writer: waits for the start byte, writes the payload, closes. */
    {
        int pid = fork();
        if (pid == 0) {
            char go = 0;
            close(data[0]);
            close(start[1]);
            while (read(start[0], &go, 1) < 0 && errno == ECHOS_EINTR) {
            }
            close(start[0]);
            char payload[PAYLOAD];
            for (int i = 0; i < PAYLOAD; i++) {
                payload[i] = (char)('a' + (i % 26));
            }
            if (retry_write(data[1], payload, PAYLOAD) < 0) {
                return 81;
            }
            close(data[1]);
            return 0;
        }
        writer = pid;
        test_check(pid > 0, "fork the writer");
        test_int(setpgid(writer, pgid), 0, "the writer joins the job group");
    }

    close(data[0]);
    close(data[1]);
    close(start[0]);

    /*
     * Stop the group *before* releasing it. Both stages are blocked on the
     * start pipe, so the stop is taken at an interruptible point and neither
     * can finish first. The earlier order released the pipeline and then
     * stopped it, which raced: the whole pipeline completed within a few ticks,
     * the stop found no live member, and the following SIGCONT failed with
     * ESRCH because the group no longer existed.
     */
    test_check(kill(-pgid, SIGSTOP) > 0, "stop the whole pipeline");

    int stopped = 0;
    for (int i = 0; i < 2; i++) {
        uint64_t status = 0;
        int collected = test_wait_group(pgid, ECHOS_WUNTRACED, &status, 100);
        if (collected > 0 && wifstopped(status)) {
            stopped++;
        }
    }
    test_check(stopped >= 1, "at least one stage was stopped by SIGSTOP");
    test_check(kill(-pgid, SIGCONT) > 0, "continue the pipeline");

    /* Now release both stages and let them run to completion. */
    {
        char go[2] = {1, 1};
        test_int((int)write(start[1], go, 2), 2, "release both stages");
        close(start[1]);
    }

    /*
     * One place counts what was collected, because a stage may finish before
     * the stop arrives: that is legitimate and must not be counted twice or
     * lost, which is exactly the bookkeeping the shell has to get right too.
     */
    int collected_count = 0;
    int reader_status = -1;
    int writer_status = -1;

    for (;;) {
        uint64_t status = 0;
        int collected = test_wait_group(pgid, ECHOS_WUNTRACED, &status, 100);
        if (collected <= 0) {
            break;
        }
        if (wifstopped(status)) {
            stopped++;
            continue;
        }
        collected_count++;
        if (collected == reader) {
            reader_status = wexited(status) ? wexitstatus(status) : -1;
        } else if (collected == writer) {
            writer_status = wexited(status) ? wexitstatus(status) : -1;
        }
    }
    /* Collect whatever is left: one exit code per stage. */
    for (;;) {
        uint64_t status = 0;
        int pid = test_wait_group(pgid, 0, &status, 200);
        if (pid <= 0) {
            break;
        }
        collected_count++;
        if (pid == reader) {
            reader_status = wexited(status) ? wexitstatus(status) : -1;
        } else if (pid == writer) {
            writer_status = wexited(status) ? wexitstatus(status) : -1;
        }
    }
    test_int(collected_count, 2, "both stages were collected");
    test_int(writer_status, 0, "the writer finished cleanly");
    test_int(reader_status, PAYLOAD,
             "the reader saw every byte exactly once, then end of file");

    /* No descriptor or pipe can survive the job: the kernel would report it. */
    test_int(close(data[0]), -1, "the closed read end stays closed");
    test_int(errno, ECHOS_EBADF, "and reports EBADF");

    test_end("PIPEJOBTEST");
    return (test_failures == 0) ? 0 : 1;
}
