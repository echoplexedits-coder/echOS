/*
 * EchOS — terminal line discipline, foreground group and termios.
 *
 * The terminal is a fixed-size object with three buffers and no allocation:
 *
 *   edit[]   the line being typed (canonical mode only)
 *   ready[]  complete input a reader may take right now
 *   (none)   output goes straight to the console driver
 *
 * Everything that changes state does so under irq_save_disable(), including the
 * check-then-block in tty_read(), so a line completed while a reader is between
 * its check and its block is never lost.
 *
 * The one subtle rule is the foreground check: a reader whose process group is
 * not the foreground group gets SIGTTIN. The signal is generated for the whole
 * group (that is what stops a pipeline, not just its first stage) and the read
 * returns -EINTR, which is the syscall boundary at which the stop is taken.
 */

#include <echos/tty.h>
#include <echos/fd.h>
#include <echos/process.h>
#include <echos/signal.h>
#include <echos/scheduler.h>
#include <echos/console.h>
#include <echos/irq.h>
#include <echos/kprintf.h>
#include <echos/abi.h>
#include <echos/types.h>

#define TTY_EDIT_MAX  128
#define TTY_READY_MAX 512

struct tty {
    bool used;
    uint32_t session;   /* owning session, 0 until claimed           */
    uint32_t fore_pgrp; /* foreground process group                  */

    struct echos_termios settings;

    char edit[TTY_EDIT_MAX];
    uint32_t edit_length;

    char ready[TTY_READY_MAX];
    uint32_t ready_head;
    uint32_t ready_size;
    bool eof_pending;

    uint64_t dropped;
    uint64_t lines;
    uint64_t signal_chars;
};

static struct tty console_tty;

static uint64_t tty_channel(struct tty *tty) {
    return (uint64_t)(uintptr_t)&tty->ready;
}

struct tty *tty_console(void) {
    return &console_tty;
}

void tty_init(void) {
    struct tty *tty = &console_tty;
    tty->used = true;
    tty->session = 0;
    tty->fore_pgrp = 0;
    tty->settings.iflag = ECHOS_ICRNL;
    tty->settings.oflag = ECHOS_OPOST;
    tty->settings.cflag = 0;
    tty->settings.lflag = ECHOS_ICANON | ECHOS_ECHO | ECHOS_ISIG | ECHOS_IEXTEN;
    for (uint32_t i = 0; i < ECHOS_NCCS; i++) {
        tty->settings.cc[i] = 0;
    }
    tty->settings.cc[ECHOS_VINTR] = 3;   /* ^C */
    tty->settings.cc[ECHOS_VQUIT] = 28;  /* ^\ */
    tty->settings.cc[ECHOS_VERASE] = 8;  /* ^H */
    tty->settings.cc[ECHOS_VKILL] = 21;  /* ^U */
    tty->settings.cc[ECHOS_VEOF] = 4;    /* ^D */
    tty->settings.cc[ECHOS_VSUSP] = 26;  /* ^Z */
    tty->settings.cc[ECHOS_VSTART] = 17; /* ^Q */
    tty->settings.cc[ECHOS_VSTOP] = 19;  /* ^S */
    tty->settings.pad[0] = 0;
    tty->settings.pad[1] = 0;
    tty->settings.pad[2] = 0;
    tty->settings.pad[3] = 0;
    tty->edit_length = 0;
    tty->ready_head = 0;
    tty->ready_size = 0;
    tty->eof_pending = false;
    tty->dropped = 0;
    tty->lines = 0;
    tty->signal_chars = 0;
}

/* Echo one character through the console. */
static void tty_echo(char c) {
    char text[2] = {c, '\0'};
    kprintf("%s", text);
}

static bool tty_echo_on(struct tty *tty) {
    return (tty->settings.lflag & ECHOS_ECHO) != 0;
}

static bool tty_canonical(struct tty *tty) {
    return (tty->settings.lflag & ECHOS_ICANON) != 0;
}

/* Append one byte to the reader-visible queue; drops it when full. */
static void tty_queue_byte(struct tty *tty, char c) {
    if (tty->ready_size >= TTY_READY_MAX) {
        tty->dropped++;
        return;
    }
    uint32_t tail = (tty->ready_head + tty->ready_size) % TTY_READY_MAX;
    tty->ready[tail] = c;
    tty->ready_size++;
}

/* Move the edited line (plus `terminator`, or none) into the ready queue. */
static void tty_commit_line(struct tty *tty, char terminator) {
    for (uint32_t i = 0; i < tty->edit_length; i++) {
        tty_queue_byte(tty, tty->edit[i]);
    }
    if (terminator != '\0') {
        tty_queue_byte(tty, terminator);
    }
    tty->edit_length = 0;
    tty->lines++;
    scheduler_wake_all(tty_channel(tty));
}

void tty_flush_input(struct tty *tty) {
    if (tty == NULL) {
        return;
    }
    uint64_t flags = irq_save_disable();
    tty->edit_length = 0;
    tty->ready_head = 0;
    tty->ready_size = 0;
    tty->eof_pending = false;
    irq_restore(flags);
}

/* Generate a terminal signal for whatever currently owns the input. */
static void tty_terminal_signal(struct tty *tty, int signum) {
    tty->signal_chars++;
    /*
     * The input queue is flushed first: the half-typed line belonged to the
     * foreground job that is about to be interrupted, and delivering it to
     * whatever runs next would be input the user never gave that program.
     */
    tty_flush_input(tty);
    if (tty->fore_pgrp != 0) {
        signal_send(NULL, -(int64_t)tty->fore_pgrp, signum);
    }
}

static void tty_erase(struct tty *tty) {
    if (tty->edit_length == 0) {
        return;
    }
    tty->edit_length--;
    if (tty_echo_on(tty)) {
        tty_echo('\b');
        tty_echo(' ');
        tty_echo('\b');
    }
}

static void tty_kill_line(struct tty *tty) {
    while (tty->edit_length > 0) {
        tty_erase(tty);
    }
}

bool tty_input(char c) {
    struct tty *tty = &console_tty;
    if (!tty->used) {
        return false;
    }

    const struct echos_termios *settings = &tty->settings;

    if ((settings->lflag & ECHOS_ISIG) != 0) {
        if ((uint8_t)c == settings->cc[ECHOS_VINTR]) {
            tty_terminal_signal(tty, SIGINT);
            return true;
        }
        if ((uint8_t)c == settings->cc[ECHOS_VQUIT]) {
            tty_terminal_signal(tty, SIGQUIT);
            return true;
        }
        if ((uint8_t)c == settings->cc[ECHOS_VSUSP]) {
            tty_terminal_signal(tty, SIGTSTP);
            return true;
        }
    }

    if ((settings->iflag & ECHOS_ICRNL) != 0 && c == '\r') {
        c = '\n';
    }

    if (!tty_canonical(tty)) {
        /*
         * Noncanonical: every byte is available at once, with no editing and
         * no line assembly. Only echo is honoured, because that is the one
         * setting a program can observe without a read.
         */
        if (tty_echo_on(tty)) {
            tty_echo(c);
        }
        tty_queue_byte(tty, c);
        scheduler_wake_all(tty_channel(tty));
        return true;
    }

    if (c == '\n') {
        if (tty_echo_on(tty)) {
            tty_echo('\n');
        }
        tty_commit_line(tty, '\n');
        return true;
    }
    if ((uint8_t)c == settings->cc[ECHOS_VERASE] || c == 127) {
        tty_erase(tty);
        return true;
    }
    if ((uint8_t)c == settings->cc[ECHOS_VKILL]) {
        tty_kill_line(tty);
        return true;
    }
    if ((settings->lflag & ECHOS_IEXTEN) != 0 &&
        (uint8_t)c == settings->cc[ECHOS_VEOF]) {
        if (tty->edit_length == 0) {
            /*
             * ^D on an empty line is end of file: a reader gets 0, which is
             * the shell's cue to exit -- and no reader is woken twice, because
             * the flag is consumed by the read that observes it.
             */
            tty->eof_pending = true;
            scheduler_wake_all(tty_channel(tty));
        } else {
            /* ^D mid-line flushes what was typed, without a newline. */
            tty_commit_line(tty, '\0');
        }
        return true;
    }

    if (tty->edit_length + 1 >= TTY_EDIT_MAX) {
        tty->dropped++;
        return false; /* a line longer than the buffer is refused, not split */
    }
    tty->edit[tty->edit_length++] = c;
    if (tty_echo_on(tty)) {
        tty_echo(c);
    }
    return true;
}

bool tty_line_ready(void) {
    struct tty *tty = &console_tty;
    return tty->ready_size > 0 || tty->eof_pending;
}

/*
 * Is this reader allowed to consume the terminal right now? A process in the
 * foreground group is; one in another session, or in another group of the same
 * session, is not. The check is repeated on every wakeup, so a job that is put
 * in the background while it waits stops at its next read.
 */
static bool tty_reader_allowed(struct tty *tty, struct process *reader) {
    if (tty->session == 0 || tty->fore_pgrp == 0) {
        return true; /* nobody has claimed the terminal yet */
    }
    if (reader == NULL) {
        return true;
    }
    if (process_sid(reader) != tty->session) {
        return false;
    }
    return process_pgid(reader) == tty->fore_pgrp;
}

int64_t tty_read(void *buffer, uint64_t length, struct process *reader) {
    struct tty *tty = &console_tty;
    if (buffer == NULL || length == 0) {
        return -ECHOS_EINVAL;
    }

    for (;;) {
        if (!tty_reader_allowed(tty, reader)) {
            /*
             * Background read. The signal goes to the reader's whole group and
             * the read fails with -EINTR; the stop is taken at the syscall
             * boundary the caller returns through. No input is consumed.
             */
            signal_send(NULL, -(int64_t)process_pgid(reader), SIGTTIN);
            return -ECHOS_EINTR;
        }

        uint64_t flags = irq_save_disable();

        if (tty->ready_size > 0) {
            uint64_t count = tty->ready_size;
            if (count > length) {
                count = length;
            }
            uint8_t *target = buffer;
            for (uint64_t i = 0; i < count; i++) {
                target[i] = (uint8_t)tty->ready[tty->ready_head];
                tty->ready_head = (tty->ready_head + 1) % TTY_READY_MAX;
            }
            tty->ready_size -= (uint32_t)count;
            irq_restore(flags);
            return (int64_t)count;
        }
        if (tty->eof_pending) {
            tty->eof_pending = false;
            irq_restore(flags);
            return 0;
        }
        if (reader == NULL) {
            irq_restore(flags);
            return -ECHOS_EAGAIN;
        }
        if (signal_interrupts_syscall(reader)) {
            irq_restore(flags);
            return -ECHOS_EINTR;
        }

        process_mark_blocked(reader);
        scheduler_block(tty_channel(tty));
        process_mark_running(reader);
        irq_restore(flags);
    }
}

uint32_t tty_foreground_pgrp(struct tty *tty) {
    return (tty != NULL) ? tty->fore_pgrp : 0;
}

/* Is there a live process in `session`? A stale owner releases the terminal. */
static bool session_live(uint32_t session) {
    uint32_t index = 0;
    struct process *process = NULL;
    while ((process = process_next_live(index, &index)) != NULL) {
        if (process_sid(process) == session) {
            return true;
        }
    }
    return false;
}

/* Does `pgid` name a live process group inside `session`? */
static bool group_live(uint32_t pgid, uint32_t session) {
    uint32_t index = 0;
    struct process *process = NULL;
    while ((process = process_next_live(index, &index)) != NULL) {
        if (process_pgid(process) == pgid && process_sid(process) == session) {
            return true;
        }
    }
    return false;
}

int64_t tty_set_foreground(struct tty *tty, struct process *process,
                           uint32_t pgid) {
    if (tty == NULL || process == NULL || pgid == 0) {
        return -ECHOS_EINVAL;
    }
    uint64_t flags = irq_save_disable();

    if (tty->session != 0 && !session_live(tty->session)) {
        /* The owner exited without releasing it; reclaim on next use. */
        tty->session = 0;
        tty->fore_pgrp = 0;
    }

    if (tty->session == 0) {
        /*
         * Association happens once, and only for a session leader putting its
         * own group in the foreground -- which is what a login shell does. That
         * is the rule that stops an unrelated process from seizing the console.
         */
        if (pgid != process_pid(process) ||
            process_pgid(process) != process_pid(process)) {
            irq_restore(flags);
            return -ECHOS_ENOTTY;
        }
        tty->session = process_sid(process);
        tty->fore_pgrp = pgid;
        irq_restore(flags);
        return 0;
    }

    if (process_sid(process) != tty->session) {
        irq_restore(flags);
        return -ECHOS_ENOTTY;
    }
    if (!group_live(pgid, tty->session)) {
        irq_restore(flags);
        return -ECHOS_EPERM;
    }

    tty->fore_pgrp = pgid;
    irq_restore(flags);
    return 0;
}

void tty_get_termios(struct tty *tty, struct echos_termios *out) {
    if (tty == NULL || out == NULL) {
        return;
    }
    uint64_t flags = irq_save_disable();
    *out = tty->settings;
    irq_restore(flags);
}

int64_t tty_set_termios(struct tty *tty, uint32_t action,
                        const struct echos_termios *settings) {
    if (tty == NULL || settings == NULL) {
        return -ECHOS_EINVAL;
    }
    if (action != ECHOS_TCSANOW && action != ECHOS_TCSADRAIN &&
        action != ECHOS_TCSAFLUSH) {
        return -ECHOS_EINVAL;
    }
    /* Only the flags this implementation honours are accepted. */
    if ((settings->lflag & ~(uint32_t)(ECHOS_ICANON | ECHOS_ECHO | ECHOS_ISIG |
                                      ECHOS_IEXTEN)) != 0) {
        return -ECHOS_EINVAL;
    }
    if ((settings->iflag & ~(uint32_t)ECHOS_ICRNL) != 0) {
        return -ECHOS_EINVAL;
    }
    if ((settings->oflag & ~(uint32_t)ECHOS_OPOST) != 0) {
        return -ECHOS_EINVAL;
    }
    for (uint32_t i = 0; i < ECHOS_NCCS; i++) {
        if (settings->cc[i] >= 0x80) {
            return -ECHOS_EINVAL; /* the decoder only produces ASCII */
        }
    }

    uint64_t flags = irq_save_disable();
    bool canonical_before = (tty->settings.lflag & ECHOS_ICANON) != 0;
    bool canonical_after = (settings->lflag & ECHOS_ICANON) != 0;
    tty->settings = *settings;
    /*
     * Leaving canonical mode would strand a half-typed line in `edit[]` where
     * no reader in the new mode would ever see it; commit it instead of
     * silently discarding the keystrokes.
     */
    if (canonical_before && !canonical_after && tty->edit_length > 0) {
        tty_commit_line(tty, '\0');
    }
    if (action == ECHOS_TCSAFLUSH) {
        tty->ready_head = 0;
        tty->ready_size = 0;
        tty->eof_pending = false;
    }
    scheduler_wake_all(tty_channel(tty));
    irq_restore(flags);
    return 0;
}

uint64_t tty_lines_completed(void) {
    return console_tty.lines;
}

uint64_t tty_bytes_dropped(void) {
    return console_tty.dropped;
}

uint64_t tty_pending_bytes(void) {
    return (uint64_t)console_tty.ready_size;
}

uint64_t tty_signal_chars(void) {
    return console_tty.signal_chars;
}
