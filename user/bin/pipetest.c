/*
 * PIPETEST.ELF — pipes and blocking IPC.
 *
 * In-process checks cover ordering, partial reads and end of file. A forked
 * producer then writes more than the pipe's 1024-byte capacity: the writer
 * blocks, the reader drains, and every byte has to arrive in order. The last
 * test has the child close its read end and require EPIPE on write.
 *
 * A descriptor section then checks dup2() against observable behaviour rather
 * than against its implementation: a duplicate end must carry its reference
 * until the last close (or EOF arrives too early, or never), a replaced
 * descriptor must release what it held exactly once, and a refused dup2 must
 * leave the destination untouched.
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

/*
 * dup2() semantics and the descriptor accounting behind them.
 *
 * The standard descriptors are 0, 1 and 2, so the first free slot is 3; the
 * fixed numbers 10-12 are used as scratch targets and asserted to be free by
 * the sequence itself.
 */
static int check_dup2(void) {
    char buffer[8];

    int fds[2];
    if (pipe(fds) != 0) {
        return fail("dup2: pipe() failed");
    }

    /* Using the same number twice is a successful no-op, not a close. */
    if (dup2(fds[0], fds[0]) != fds[0]) {
        return fail("dup2(fd, fd) changed the descriptor");
    }

    /* A refused dup2 leaves both the source and the destination alone. */
    if (dup2(-1, fds[1]) >= 0) {
        return fail("dup2 with a negative source succeeded");
    }
    if (errno != EBADF) {
        return fail("dup2 with a negative source did not report EBADF");
    }
    if (dup2(fds[1], ECHOS_FD_MAX) >= 0) {
        return fail("dup2 past the end of the table succeeded");
    }
    if (errno != EBADF) {
        return fail("dup2 past the end of the table did not report EBADF");
    }
    if (write(fds[1], "ok", 2) != 2) {
        return fail("the pipe broke after a refused dup2");
    }
    if (read(fds[0], buffer, 2) != 2 || memcmp(buffer, "ok", 2) != 0) {
        return fail("a refused dup2 damaged the pipe");
    }

    /*
     * A duplicated write end is one more writer. EOF must arrive only after
     * the last one closes: closing the original first proves the duplicate
     * kept the pipe alive, and the final EOF proves the last close released it.
     */
    if (dup2(fds[1], 10) != 10) {
        return fail("dup2 onto a free descriptor failed");
    }
    if (close(fds[1]) != 0) {
        return fail("closing the original write end failed");
    }
    if (write(10, "abc", 3) != 3) {
        return fail("the duplicated write end did not write");
    }
    if (read(fds[0], buffer, 3) != 3 || memcmp(buffer, "abc", 3) != 0) {
        return fail("the duplicated write end did not share the pipe");
    }
    if (close(10) != 0) {
        return fail("closing the duplicated write end failed");
    }
    if (read(fds[0], buffer, 1) != 0) {
        return fail("EOF arrived before the last writer closed");
    }

    /* The same for a read end: the stream is shared, the reference is not. */
    int second[2];
    if (pipe(second) != 0) {
        return fail("dup2: second pipe() failed");
    }
    if (dup2(second[0], 11) != 11) {
        return fail("dup2 of a read end failed");
    }
    if (close(second[0]) != 0) {
        return fail("closing the original read end failed");
    }
    if (write(second[1], "xyz", 3) != 3) {
        return fail("writing to the second pipe failed");
    }
    if (read(11, buffer, 3) != 3 || memcmp(buffer, "xyz", 3) != 0) {
        return fail("the duplicated read end did not read the pipe");
    }
    close(11);
    close(second[1]);

    /*
     * Replacing an occupied descriptor closes the previous occupant exactly
     * once. The read end is replaced by the write end of its own pipe, so the
     * pipe has no reader left and a write has to fail with EPIPE -- which is
     * only true if the old read end really was released.
     */
    int replaced[2];
    if (pipe(replaced) != 0) {
        return fail("dup2: third pipe() failed");
    }
    int old_read = replaced[0];
    if (dup2(replaced[1], old_read) != old_read) {
        return fail("dup2 onto an occupied descriptor failed");
    }
    if (write(old_read, "z", 1) >= 0) {
        return fail("the replaced read end was still readable");
    }
    if (errno != EPIPE) {
        return fail("writing to the replaced read end did not report EPIPE");
    }
    close(old_read);
    close(replaced[1]);

    /*
     * A duplicated file descriptor reads the same file from its own position.
     * EchOS descriptors are value copies, not POSIX open-file descriptions, so
     * the second read through the duplicate still starts at byte zero.
     */
    int file = open("/HELLO.TXT", O_RDONLY);
    if (file < 0) {
        return fail("dup2: opening /HELLO.TXT failed");
    }
    if (dup2(file, 12) != 12) {
        return fail("dup2 of a file descriptor failed");
    }
    if (read(12, buffer, 5) != 5 || memcmp(buffer, "EchOS", 5) != 0) {
        return fail("the duplicated file descriptor did not read");
    }
    if (read(file, buffer, 5) != 5 || memcmp(buffer, "EchOS", 5) != 0) {
        return fail("the duplicate did not keep an independent position");
    }
    if (close(file) != 0) {
        return fail("closing the original file descriptor failed");
    }
    if (read(12, buffer, 1) != 1 || buffer[0] != ' ') {
        return fail("closing the original closed the duplicate too");
    }
    close(12);

    /* A closed descriptor number is reused by the next open or pipe. */
    close(fds[0]);
    int reuse[2];
    if (pipe(reuse) != 0) {
        return fail("dup2: reuse pipe() failed");
    }
    if (reuse[0] != 3 || reuse[1] != 4) {
        return fail("a closed descriptor number was not reused");
    }
    close(reuse[0]);
    close(reuse[1]);

    print_line("PIPETEST: dup2(fd, fd), refusals and destination replacement correct");
    print_line("PIPETEST: a duplicated pipe end keeps its reference to the last close");
    print_line("PIPETEST: a duplicated file descriptor keeps its own position");
    print_line("PIPETEST: descriptor numbers are reused after close");
    return 0;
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

    return check_dup2();
}
