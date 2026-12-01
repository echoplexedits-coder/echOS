/*
 * EchOS — the keyboard-to-terminal bridge.
 *
 * This file is now only a transport. IRQ1 appends one decoded key to a small
 * lock-free ring; console_input_poll(), which runs in thread context (the
 * shell's read syscall, the idle loop, the boot test), drains that ring into
 * the terminal's line discipline in kernel/drivers/tty.c.
 *
 * Keeping the split is what Milestone 18 requires: the interrupt handler
 * appends a byte and returns, and every decision that can generate a signal,
 * echo, or wake a process happens later, in a context that is allowed to do it.
 *
 * The public functions below keep their Milestone 9 signatures because the
 * console descriptor, the boot tests and the shell all use them; the state they
 * expose (lines, dropped bytes, pending input) is the terminal's.
 */

#include <echos/console_input.h>
#include <echos/tty.h>
#include <echos/console.h>
#include <echos/process.h>
#include <echos/scheduler.h>
#include <echos/irq.h>
#include <echos/abi.h>
#include <echos/types.h>

static volatile char raw[CONSOLE_RAW_MAX];
static volatile uint32_t raw_head;
static volatile uint32_t raw_tail;
static uint64_t raw_dropped;

static void raw_push(char c) {
    uint32_t head = raw_head;
    if (head - raw_tail >= CONSOLE_RAW_MAX) {
        raw_dropped++;
        return;
    }
    raw[head % CONSOLE_RAW_MAX] = c;
    raw_head = head + 1;
}

void console_input_key(char ascii) {
    /*
     * Control codes are forwarded too (0x01-0x1F), because that is how ^C, ^Z,
     * ^D and the other line-discipline characters reach tty_input(). Newline
     * and backspace keep their dedicated entry points: they are line events and
     * must never be inserted into the edit buffer as data.
     */
    if (ascii == '\n' || ascii == '\b') {
        return;
    }
    if (ascii >= 0x01 && ascii < 0x7F) {
        raw_push(ascii);
    }
}

void console_input_backspace(void) {
    raw_push('\b');
}

void console_input_enter(void) {
    raw_push('\n');
}

void console_input_poll(void) {
    for (;;) {
        uint32_t tail = raw_tail;
        if (tail == raw_head) {
            break;
        }
        char c = raw[tail % CONSOLE_RAW_MAX];
        raw_tail = tail + 1;
        if (c == '\b') {
            /* The line discipline erases; it never sees a 0x08 key code. */
            (void)tty_input(127);
        } else {
            (void)tty_input(c);
        }
    }
}

bool console_input_ready(void) {
    return tty_line_ready();
}

int64_t console_input_read(void *buffer, uint64_t length) {
    return tty_read(buffer, length, process_current());
}

uint64_t console_input_dropped(void) {
    return tty_bytes_dropped() + raw_dropped;
}

uint64_t console_input_lines(void) {
    return tty_lines_completed();
}

uint64_t console_input_pending(void) {
    return tty_pending_bytes();
}
