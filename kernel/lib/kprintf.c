/*
 * EchOS — minimal kernel formatted output.
 *
 * Every character goes to the serial console (so automated tests and
 * headless QEMU runs capture it) and to the framebuffer console when one
 * is attached.
 */

#include <stdarg.h>

#include <echos/kprintf.h>
#include <echos/types.h>
#include <echos/irq.h>
#include <echos/serial.h>
#include <echos/console.h>

static void emit(char c) {
    serial_putc(c);
    console_putc(c);
}

static void emit_string(const char *s) {
    if (s == NULL) {
        s = "(null)";
    }
    while (*s != '\0') {
        emit(*s++);
    }
}

static void emit_unsigned(uint64_t value, unsigned base, bool upper,
                          bool zero_pad, unsigned width) {
    static const char lower_digits[] = "0123456789abcdef";
    static const char upper_digits[] = "0123456789ABCDEF";
    const char *digits = upper ? upper_digits : lower_digits;
    char buffer[32];
    unsigned len = 0;

    if (value == 0) {
        buffer[len++] = '0';
    }
    while (value != 0) {
        buffer[len++] = digits[value % base];
        value /= base;
    }
    while (len < width) {
        emit(zero_pad ? '0' : ' ');
        width--;
    }
    while (len > 0) {
        emit(buffer[--len]);
    }
}

/*
 * Output is made atomic with respect to the timer: a thread preempted halfway
 * through a line would otherwise let the next thread interleave its characters
 * into the middle of it, and the console cursor state is shared.
 */
void kprintf(const char *format, ...) {
    va_list args;

    if (format == NULL) {
        return;
    }

    uint64_t flags = irq_save_disable();

    va_start(args, format);

    for (const char *p = format; *p != '\0'; p++) {
        if (*p != '%') {
            emit(*p);
            continue;
        }

        p++;
        bool zero_pad = false;
        unsigned width = 0;

        if (*p == '0') {
            zero_pad = true;
            p++;
        }
        while (*p >= '0' && *p <= '9') {
            width = width * 10 + (unsigned)(*p - '0');
            p++;
        }

        unsigned long_length = 0;
        while (*p == 'l') {
            long_length++;
            p++;
        }

        switch (*p) {
            case 'd':
            case 'i': {
                int64_t v = (long_length > 0)
                                ? (int64_t)va_arg(args, long long)
                                : (int64_t)va_arg(args, int);
                if (v < 0) {
                    emit('-');
                    emit_unsigned((uint64_t)(-v), 10, false, zero_pad, width);
                } else {
                    emit_unsigned((uint64_t)v, 10, false, zero_pad, width);
                }
                break;
            }
            case 'u': {
                uint64_t v = (long_length > 0)
                                 ? va_arg(args, unsigned long long)
                                 : (uint64_t)va_arg(args, unsigned int);
                emit_unsigned(v, 10, false, zero_pad, width);
                break;
            }
            case 'x':
            case 'X': {
                uint64_t v = (long_length > 0)
                                 ? va_arg(args, unsigned long long)
                                 : (uint64_t)va_arg(args, unsigned int);
                emit_unsigned(v, 16, *p == 'X', zero_pad, width);
                break;
            }
            case 'p':
                emit_string("0x");
                emit_unsigned((uint64_t)(uintptr_t)va_arg(args, void *), 16,
                              false, true, 16);
                break;
            case 'c':
                emit((char)va_arg(args, int));
                break;
            case 's':
                emit_string(va_arg(args, const char *));
                break;
            case '%':
                emit('%');
                break;
            case '\0':
                p--;
                break;
            default:
                emit('%');
                emit(*p);
                break;
        }
    }

    va_end(args);

    irq_restore(flags);
}
