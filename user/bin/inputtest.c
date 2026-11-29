/*
 * INPUTTEST.ELF — console input from ring 3.
 *
 * Reads two lines from stdin (fd 0). The first read blocks until a full line
 * has been typed; the kernel assembles the line, echoes it and wakes this
 * process. The program requires the two lines to be "hello" and "world", so
 * injected keystrokes are checked end to end rather than merely counted.
 *
 * The lines after a failed read are a tripwire: if the kernel returned fake
 * data the assertions below would fail, and the boot test checks the exit
 * status.
 */
#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define LINE_MAX 64

static int fail(const char *message) {
    printf("INPUTTEST: FAILED - %s\n", message);
    return 1;
}

/* Strip the line ending, return the length. */
static int trim(char *text) {
    int length = (int)strlen(text);
    while (length > 0 &&
           (text[length - 1] == '\n' || text[length - 1] == '\r')) {
        text[--length] = '\0';
    }
    return length;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    char line[LINE_MAX];
    print_line("INPUTTEST: waiting for two lines on stdin");

    ssize_t got = read(ECHOS_FD_STDIN, line, sizeof(line) - 1);
    if (got <= 0) {
        printf("INPUTTEST: first read returned %d, errno %d\n", (int)got,
               errno);
        return fail("the first line could not be read");
    }
    line[got] = '\0';
    int length = trim(line);
    printf("INPUTTEST: first line \"%s\" (%d bytes)\n", line, length);
    if (strcmp(line, "hello") != 0) {
        return fail("the first line was not the one that was typed");
    }

    got = read(ECHOS_FD_STDIN, line, sizeof(line) - 1);
    if (got <= 0) {
        printf("INPUTTEST: second read returned %d, errno %d\n", (int)got,
               errno);
        return fail("the second line could not be read");
    }
    line[got] = '\0';
    length = trim(line);
    printf("INPUTTEST: second line \"%s\" (%d bytes)\n", line, length);
    if (strcmp(line, "world") != 0) {
        return fail("the second line was not the one that was typed");
    }

    print_line("INPUTTEST: two lines received through the console input path");
    return 0;
}
