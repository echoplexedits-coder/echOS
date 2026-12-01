/*
 * TTYTEST — the terminal control interface (Milestone 18).
 *
 * Proves the termios round trip, flag validation, character configuration, the
 * descriptor check, and the foreground process-group API including a refusal
 * for a group that is not in this session.
 *
 * It deliberately never reads: a test that blocks on the terminal would depend
 * on a human typing.
 */
#include <echos/unistd.h>
#include <echos/runtime.h>
#include <echos/signal.h>
#include <echos/testutil.h>

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    test_begin("TTYTEST");

    struct echos_termios settings;
    test_int(tcgetattr(ECHOS_FD_STDIN, &settings), 0, "tcgetattr(stdin)");
    test_check((settings.lflag & ECHOS_ICANON) != 0, "canonical mode is default");
    test_check((settings.lflag & ECHOS_ECHO) != 0, "echo is on by default");
    test_check((settings.lflag & ECHOS_ISIG) != 0, "signal characters are on");
    test_int(settings.cc[ECHOS_VINTR], 3, "INTR defaults to ^C");
    test_int(settings.cc[ECHOS_VEOF], 4, "EOF defaults to ^D");

    /* Turn echo off and read it back. */
    {
        struct echos_termios changed = settings;
        changed.lflag &= ~(uint32_t)ECHOS_ECHO;
        test_int(tcsetattr(ECHOS_FD_STDIN, ECHOS_TCSANOW, &changed), 0,
                 "tcsetattr clears ECHO");
        struct echos_termios readback;
        test_int(tcgetattr(ECHOS_FD_STDIN, &readback), 0, "read it back");
        test_int((int)(readback.lflag & ECHOS_ECHO), 0, "ECHO is off");
        test_int(tcsetattr(ECHOS_FD_STDIN, ECHOS_TCSANOW, &settings), 0,
                 "restore ECHO");
    }

    /* A configurable erase character really is configurable. */
    {
        struct echos_termios changed = settings;
        changed.cc[ECHOS_VERASE] = 0x7F; /* DEL */
        changed.cc[ECHOS_VINTR] = 0x03;
        test_int(tcsetattr(ECHOS_FD_STDIN, ECHOS_TCSADRAIN, &changed), 0,
                 "configure VERASE");
        struct echos_termios readback;
        test_int(tcgetattr(ECHOS_FD_STDIN, &readback), 0, "read it back");
        test_int(readback.cc[ECHOS_VERASE], 0x7F, "VERASE is 0x7F");
        test_int(tcsetattr(ECHOS_FD_STDIN, ECHOS_TCSAFLUSH, &settings), 0,
                 "restore the defaults");
    }

    /* Validation: a flag this terminal does not implement is refused. */
    {
        struct echos_termios bogus = settings;
        bogus.lflag |= 0x00000100u; /* some unimplemented lflag bit */
        test_int(tcsetattr(ECHOS_FD_STDIN, ECHOS_TCSANOW, &bogus), -1,
                 "unknown lflag bit is refused");
        test_int(errno, ECHOS_EINVAL, "refusal is EINVAL");
        test_int(tcsetattr(ECHOS_FD_STDIN, 99, &settings), -1,
                 "unknown action is refused");
        test_int(errno, ECHOS_EINVAL, "that refusal is EINVAL too");
    }

    /* Only the standard descriptors are the terminal. */
    test_int(tcgetattr(9, &settings), -1, "tcgetattr on a non-terminal fd");
    test_int(errno, ECHOS_ENOTTY, "refusal is ENOTTY");

    /* Foreground process group. */
    {
        int fg = tcgetpgrp(ECHOS_FD_STDIN);
        test_int(fg, getpgrp(), "the foreground group is this job");
        test_int(tcsetpgrp(ECHOS_FD_STDIN, getpgrp()), 0,
                 "tcsetpgrp to ourselves is allowed");
        test_int(tcsetpgrp(ECHOS_FD_STDIN, 999999), -1,
                 "tcsetpgrp to a group that does not exist");
        test_int(errno, ECHOS_EPERM, "that refusal is EPERM");
        test_int(tcsetpgrp(ECHOS_FD_STDIN, 0), -1, "tcsetpgrp(0) is invalid");
        test_int(errno, ECHOS_EINVAL, "that refusal is EINVAL");
    }

    test_end("TTYTEST");
    return (test_failures == 0) ? 0 : 1;
}
