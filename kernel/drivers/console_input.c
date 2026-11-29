/*
 * EchOS — console input: raw key ring, line assembly, blocking reads.
 *
 * Two buffers, two contexts:
 *
 *   raw[]   filled by IRQ1 (console_input_key), drained anywhere
 *   line[]  assembled and echoed by console_input_poll() in thread context
 *
 * A finished line stays in `line` until a reader takes it. `ready` says one is
 * waiting, and the console wait channel is woken whenever a line completes.
 * If a second line arrives before the first is read, the newest is appended
 * only when there is room; otherwise the extra characters are counted in
 * `dropped` instead of overwriting input the user already typed.
 */

#include <echos/console_input.h>
#include <echos/console.h>
#include <echos/process.h>
#include <echos/scheduler.h>
#include <echos/irq.h>
#include <echos/kprintf.h>
#include <echos/abi.h>
#include <echos/types.h>

static volatile char raw[CONSOLE_RAW_MAX];
static volatile uint32_t raw_head;
static volatile uint32_t raw_tail;
static uint64_t dropped;

static char line[CONSOLE_LINE_MAX];
static uint32_t line_length;
static bool line_ready;

static uint64_t lines_completed;

/* The channel is this object's address; nothing else can collide with it. */
static uint64_t console_channel(void) {
    return (uint64_t)(uintptr_t)&line;
}

static void raw_push(char c) {
    uint32_t head = raw_head;
    if (head - raw_tail >= CONSOLE_RAW_MAX) {
        dropped++;
        return;
    }
    raw[head % CONSOLE_RAW_MAX] = c;
    raw_head = head + 1;
}

void console_input_key(char ascii) {
    if (ascii >= 0x20 && ascii < 0x7F) {
        raw_push(ascii);
    }
}

void console_input_backspace(void) {
    raw_push('\b');
}

void console_input_enter(void) {
    raw_push('\n');
}

static void echo_char(char c) {
    char text[2] = {c, '\0'};
    kprintf("%s", text);
}

void console_input_poll(void) {
    for (;;) {
        uint32_t tail = raw_tail;
        if (tail == raw_head) {
            break;
        }
        char c = raw[tail % CONSOLE_RAW_MAX];
        raw_tail = tail + 1;

        if (line_ready) {
            /*
             * One line is already waiting; typing ahead is dropped until the
             * next Enter, and that Enter must start an empty line rather than
             * append to the finished one.
             */
            if (c == '\n') {
                line_ready = false;
                line_length = 0;
            }
            continue;
        }

        if (c == '\n') {
            if (line_length + 1 < CONSOLE_LINE_MAX) {
                line[line_length++] = '\n';
            }
            echo_char('\n');
            line_ready = true;
            lines_completed++;
            scheduler_wake_all(console_channel());
            continue;
        }

        if (c == '\b') {
            if (line_length > 0) {
                line_length--;
                echo_char('\b');
            }
            continue;
        }

        if (line_length + 1 < CONSOLE_LINE_MAX) {
            line[line_length++] = c;
            echo_char(c);
        } else {
            dropped++;
        }
    }
}

bool console_input_ready(void) {
    return line_ready;
}

int64_t console_input_read(void *buffer, uint64_t length) {
    if (buffer == NULL || length == 0) {
        return -ECHOS_EINVAL;
    }

    struct process *process = process_current();

    for (;;) {
        console_input_poll();

        uint64_t flags = irq_save_disable();
        if (line_ready) {
            uint64_t count = line_length;
            if (count > length) {
                count = length; /* the rest stays buffered for the next read */
            }
            uint8_t *target = buffer;
            for (uint64_t i = 0; i < count; i++) {
                target[i] = (uint8_t)line[i];
            }
            if (count == line_length) {
                line_length = 0;
                line_ready = false;
            } else {
                /* Shift the remainder down; it is still the same line. */
                uint64_t left = line_length - count;
                for (uint64_t i = 0; i < left; i++) {
                    line[i] = line[count + i];
                }
                line_length = (uint32_t)left;
            }
            irq_restore(flags);
            return (int64_t)count;
        }

        if (process == NULL) {
            /* Kernel context has no thread to block; report "nothing yet". */
            irq_restore(flags);
            return -ECHOS_EAGAIN;
        }

        process_mark_blocked(process);
        scheduler_block(console_channel());
        process_mark_running(process);
        irq_restore(flags);
    }
}

uint64_t console_input_dropped(void) {
    return dropped;
}

uint64_t console_input_lines(void) {
    return lines_completed;
}

uint64_t console_input_pending(void) {
    return line_ready ? line_length : 0;
}
