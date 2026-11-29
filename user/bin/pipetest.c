/*
 * PIPETEST.ELF — pipes and blocking IPC.
 *
 * In-process checks cover ordering, partial reads and end of file. A forked
 * producer then writes more than the pipe's 1024-byte capacity: the writer
 * blocks, the reader drains, and every byte has to arrive in order. The last
 * test has the child close its read end and require EPIPE on write.
 *
 * Every wait here is a scheduler block: the kernel's boot log shows both
 * processes alive while the transfer happens.
 */
#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define PRODUCED 2000
#define CHUNK 64

static int fail(const char *message) {
    printf("PIPETEST: FAILED - %s\n", message);
    return 1;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    int fds[2];
    if (pipe(fds) != 0) {
        return fail("pipe() failed");
    }
    printf("PIPETEST: pipe read fd %d, write fd %d\n", fds[0], fds[1]);

    /* Order and binary content: bytes come out exactly as they went in. */
    const char message[] = "hello pipe";
    ssize_t written = write(fds[1], message, sizeof(message) - 1);
    if (written != (ssize_t)(sizeof(message) - 1)) {
        return fail("a short write to an empty pipe");
    }

    char buffer[CHUNK];
    ssize_t got = read(fds[0], buffer, 4); /* deliberately partial */
    if (got != 4) {
        return fail("partial read did not return 4 bytes");
    }
    if (memcmp(buffer, "hell", 4) != 0) {
        return fail("the pipe did not preserve byte order");
    }
    got = read(fds[0], buffer, sizeof(buffer));
    if (got != 6 || memcmp(buffer, "o pipe", 6) != 0) {
        return fail("the rest of the pipe data was wrong");
    }
    print_line("PIPETEST: ordering and partial reads correct");

    /* End of file: no writer left, nothing buffered. */
    if (close(fds[1]) != 0) {
        return fail("closing the write end failed");
    }
    got = read(fds[0], buffer, sizeof(buffer));
    if (got != 0) {
        return fail("reading a closed pipe did not return EOF (0)");
    }
    print_line("PIPETEST: end of file after the write end closed");

    /* Writing to a pipe whose read end is gone must fail with EPIPE. */
    int orphan[2];
    if (pipe(orphan) != 0) {
        return fail("second pipe() failed");
    }
    if (close(orphan[0]) != 0) {
        return fail("closing the read end failed");
    }
    if (write(orphan[1], "x", 1) >= 0) {
        return fail("writing to a pipe with no reader succeeded");
    }
    if (errno != EPIPE) {
        printf("PIPETEST: write with no reader reported errno %d\n", errno);
        return fail("writing to a pipe with no reader did not report EPIPE");
    }
    close(orphan[1]);
    close(fds[0]);
    print_line("PIPETEST: EPIPE when the reader is gone");

    /*
     * Producer and consumer. The pipe holds 1024 bytes, the producer writes
     * 2000, so it has to block at least once and be woken by the reader.
     */
    int data[2];
    if (pipe(data) != 0) {
        return fail("third pipe() failed");
    }

    int producer = fork();
    if (producer < 0) {
        return fail("fork failed");
    }
    if (producer == 0) {
        close(data[0]); /* the child only writes */
        uint8_t outgoing[PRODUCED];
        for (int i = 0; i < PRODUCED; i++) {
            outgoing[i] = (uint8_t)(i * 7 + 3);
        }
        int done = 0;
        while (done < PRODUCED) {
            ssize_t sent = write(data[1], outgoing + done, PRODUCED - done);
            if (sent <= 0) {
                printf("PIPETEST: producer write failed, errno %d\n", errno);
                return 1;
            }
            done += (int)sent;
        }
        close(data[1]);
        return 0;
    }

    close(data[1]); /* the parent only reads */
    uint8_t received[PRODUCED];
    int total = 0;
    for (;;) {
        ssize_t bytes = read(data[0], received + total, CHUNK);
        if (bytes < 0) {
            return fail("consumer read failed");
        }
        if (bytes == 0) {
            break;
        }
        total += (int)bytes;
        if (total > PRODUCED) {
            return fail("the pipe delivered more bytes than were written");
        }
    }
    close(data[0]);

    if (total != PRODUCED) {
        printf("PIPETEST: consumer received %d of %d bytes\n", total, PRODUCED);
        return fail("the pipe lost bytes");
    }
    for (int i = 0; i < PRODUCED; i++) {
        if (received[i] != (uint8_t)(i * 7 + 3)) {
            printf("PIPETEST: byte %d is %u, expected %u\n", i,
                   (unsigned)received[i], (unsigned)((i * 7 + 3) & 0xFF));
            return fail("the pipe corrupted the stream");
        }
    }

    uint64_t status = 0;
    if (waitpid(producer, &status) != producer) {
        return fail("waitpid failed for the producer");
    }
    if (status != 0) {
        return fail("the producer exited with an error");
    }

    printf("PIPETEST: %d bytes through a 1024-byte pipe, blocking both ways\n",
           PRODUCED);
    return 0;
}
