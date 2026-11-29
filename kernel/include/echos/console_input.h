/* EchOS — keyboard-to-user console input path (Milestone 9) */
#ifndef ECHOS_CONSOLE_INPUT_H
#define ECHOS_CONSOLE_INPUT_H

#include <echos/types.h>

/*
 * PS/2 driver -> raw queue -> line assembler -> waiting reader -> SYS_READ.
 *
 * The interrupt handler does the least possible work: it appends one byte to
 * the raw ring. Everything that touches the console (echoing, backspace,
 * scrolling) happens in console_input_poll(), which runs in thread context --
 * from the idle loop, from the shell's read syscall, and from the boot test --
 * never inside IRQ1. A slow framebuffer write therefore cannot delay the
 * keyboard interrupt.
 *
 * Input is line buffered: a reader is woken when Enter has completed a line,
 * and receives that line including the trailing '\n'. A read that is already
 * waiting blocks on the console's wait channel; it does not poll.
 */

#define CONSOLE_LINE_MAX 128
#define CONSOLE_RAW_MAX  256

/* IRQ-time entry: one decoded key press. Fast, bounded, no I/O. */
void console_input_key(char ascii);
void console_input_backspace(void);
void console_input_enter(void);

/* Thread-time: drain the raw ring, echo, and complete lines. */
void console_input_poll(void);

/* True when a complete line is waiting for a reader. */
bool console_input_ready(void);

/*
 * Blocking read of one line (including '\n'). Copies at most `length` bytes,
 * returns the count, or 0 when `length` is 0. A line longer than the caller's
 * buffer is delivered in pieces: the rest stays buffered for the next call.
 * The caller must be a process; kernel context gets -EAGAIN.
 */
int64_t console_input_read(void *buffer, uint64_t length);

/* Diagnostics and leak checks. */
uint64_t console_input_dropped(void);
uint64_t console_input_lines(void);
uint64_t console_input_pending(void);

#endif /* ECHOS_CONSOLE_INPUT_H */
