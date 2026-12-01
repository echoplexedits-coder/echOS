/*
 * EchOS — the terminal abstraction (Milestone 18).
 *
 * Until now the console input path was one line assembler bolted to the PS/2
 * driver. This module is the terminal itself: a line discipline, a foreground
 * process group, a session owner and a small termios. The keyboard driver still
 * only decodes keys and queues bytes; console_input_poll() (thread context,
 * never IRQ context) feeds them here, so no process-control logic ever runs
 * inside an interrupt.
 *
 * What a caller can rely on:
 *
 *   - reads are line buffered in canonical mode (ICANON) and deliver whatever
 *     is available in noncanonical mode;
 *   - a read from a background process group (or from outside the terminal's
 *     session) generates SIGTTIN and returns -EINTR instead of stealing the
 *     foreground's input;
 *   - the input characters that generate signals (INTR, QUIT, SUSP) are
 *     delivered to the foreground process group, and the input queue is
 *     flushed first, so a ^C is not followed by the stale half-line;
 *   - the queue is a fixed buffer: a full queue increments a counter and drops
 *     the newest characters. It can never grow into unrelated memory.
 *
 * Only canonical-mode editing is implemented (VERASE, VKILL, VEOF, INTR, QUIT,
 * SUSP). There is one terminal -- the console -- and no window-size ioctl, so
 * TIOCGWINSZ is not part of the ABI here.
 */
#ifndef ECHOS_TTY_H
#define ECHOS_TTY_H

#include <echos/types.h>
#include <echos/abi.h>

struct process;
struct tty;

/* The console terminal. Never NULL after tty_init(). */
struct tty *tty_console(void);

/* Install the default settings. Called once at boot. */
void tty_init(void);

/*
 * Feed one decoded key. Thread context only; echoes and applies the line
 * discipline. Returns true when the character became part of a line.
 */
bool tty_input(char c);

/* A complete line (or EOF) is waiting for a reader. */
bool tty_line_ready(void);

/*
 * Blocking read. Returns bytes read, 0 at an EOF character, or a negative
 * -errno (-EINTR when a signal interrupted it, including the SIGTTIN a
 * background reader is given).
 */
int64_t tty_read(void *buffer, uint64_t length, struct process *reader);

/* Foreground process group of the console terminal (0 when unclaimed). */
uint32_t tty_foreground_pgrp(struct tty *tty);

/*
 * tcsetpgrp(). `process` must belong to the terminal's session (or be the
 * session leader claiming an unclaimed terminal). Returns 0 or -errno.
 */
int64_t tty_set_foreground(struct tty *tty, struct process *process,
                           uint32_t pgid);

/* tcgetattr()/tcsetattr(). The caller validates the user pointers. */
void tty_get_termios(struct tty *tty, struct echos_termios *out);
int64_t tty_set_termios(struct tty *tty, uint32_t action,
                        const struct echos_termios *settings);

/* Discard everything typed but not read. */
void tty_flush_input(struct tty *tty);

/* Counters and diagnostics. */
uint64_t tty_lines_completed(void);
uint64_t tty_bytes_dropped(void);
uint64_t tty_pending_bytes(void);
uint64_t tty_signal_chars(void);

#endif /* ECHOS_TTY_H */
