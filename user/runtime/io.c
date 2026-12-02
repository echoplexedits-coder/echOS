/*
 * EchOS — user-space output helpers.
 *
 * Every routine here ends up in write(1, ...). The kernel's SYS_WRITE accepts
 * at most SYS_WRITE_MAX bytes per call, so a long string is split into chunks
 * by this layer instead of being silently cut off or refused.
 */

#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/types.h>
#include <echos/unistd.h>

#include <stdarg.h>

/* write() in SYS_WRITE_MAX-sized pieces; returns total bytes written. */
static int write_all(const char *text, size_t length) {
    size_t done = 0;
    while (done < length) {
        size_t chunk = length - done;
        if (chunk > SYS_WRITE_MAX) {
            chunk = SYS_WRITE_MAX;
        }
        ssize_t written = write(ECHOS_FD_STDOUT, text + done, chunk);
        if (written <= 0) {
            return (done != 0) ? (int)done : (int)written;
        }
        done += (size_t)written;
    }
    return (int)done;
}

int print(const char *text) {
    if (text == NULL) {
        return -1;
    }
    return write_all(text, strlen(text));
}

int print_line(const char *text) {
    int total = print(text);
    if (total < 0) {
        return total;
    }
    total += print("\n");
    return total;
}

/* Decimal, signed. */
int print_int(int64_t value) {
    char digits[24];
    size_t count = 0;
    bool negative = value < 0;

    /* Build the digits backwards; INT64_MIN stays representable as uint64. */
    uint64_t magnitude = negative ? (~(uint64_t)value + 1) : (uint64_t)value;
    do {
        digits[count++] = (char)('0' + (magnitude % 10));
        magnitude /= 10;
    } while (magnitude != 0);

    char text[25];
    size_t at = 0;
    if (negative) {
        text[at++] = '-';
    }
    while (count > 0) {
        text[at++] = digits[--count];
    }
    text[at] = '\0';
    return print(text);
}

int print_uint(uint64_t value) {
    char digits[24];
    size_t count = 0;
    do {
        digits[count++] = (char)('0' + (value % 10));
        value /= 10;
    } while (value != 0);

    char text[24];
    size_t at = 0;
    while (count > 0) {
        text[at++] = digits[--count];
    }
    text[at] = '\0';
    return print(text);
}

int print_hex(uint64_t value) {
    static const char digits[] = "0123456789abcdef";
    char text[19];
    text[0] = '0';
    text[1] = 'x';
    for (int i = 0; i < 16; i++) {
        text[2 + i] = digits[(value >> (60 - 4 * i)) & 0xF];
    }
    text[18] = '\0';
    return print(text);
}

int print_ptr(const void *pointer) {
    return print_hex((uint64_t)(uintptr_t)pointer);
}

const char *getenv(const char *name) {
    /*
     * The environment is the array the kernel passed on the initial stack.
     * It is found again through the auxv-free path: the runtime keeps the
     * pointer in a global set by echos_start (see below).
     */
    extern char **echos_envp;
    if (name == NULL || echos_envp == NULL) {
        return NULL;
    }
    size_t name_length = strlen(name);
    for (char **entry = echos_envp; *entry != NULL; entry++) {
        if (strncmp(*entry, name, name_length) == 0 &&
            (*entry)[name_length] == '=') {
            return *entry + name_length + 1;
        }
    }
    return NULL;
}

int printf(const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);

    int total = 0;
    for (const char *at = format; *at != '\0'; at++) {
        if (*at != '%') {
            char one[2] = {*at, '\0'};
            int written = print(one);
            if (written < 0) {
                va_end(arguments);
                return written;
            }
            total += written;
            continue;
        }

        at++;
        switch (*at) {
            case 's': {
                const char *text = va_arg(arguments, const char *);
                total += print(text != NULL ? text : "(null)");
                break;
            }
            case 'c': {
                char one[2] = {(char)va_arg(arguments, int), '\0'};
                total += print(one);
                break;
            }
            case 'd':
            case 'i':
                total += print_int((int64_t)va_arg(arguments, int));
                break;
            case 'u':
                total += print_uint((uint64_t)va_arg(arguments, unsigned));
                break;
            case 'l':
                /* Length modifier: `%llu` and friends read a 64-bit value. */
                at++;
                if (*at == 'l') at++;
                switch (*at) {
                    case 'u':
                        total += print_uint(
                            (uint64_t)va_arg(arguments, unsigned long long));
                        break;
                    case 'd':
                    case 'i':
                        total += print_int((int64_t)va_arg(arguments, long long));
                        break;
                    case 'x':
                        total += print_hex(
                            (uint64_t)va_arg(arguments, unsigned long long));
                        break;
                    default: {
                        char pair[4] = {'%', 'l', *at, '\0'};
                        total += print(pair);
                        break;
                    }
                }
                break;
            case 'x':
                total += print_hex((uint64_t)va_arg(arguments, unsigned));
                break;
            case 'p':
                total += print_ptr(va_arg(arguments, void *));
                break;
            case '%':
                total += print("%");
                break;
            case '\0':
                va_end(arguments);
                return total;
            default: {
                /* Unknown conversion: print it verbatim, never guess. */
                char pair[3] = {'%', *at, '\0'};
                total += print(pair);
                break;
            }
        }
    }

    va_end(arguments);
    return total;
}
