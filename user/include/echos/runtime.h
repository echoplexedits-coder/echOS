/*
 * EchOS — user-space runtime.
 *
 * Every EchOS program is entered through this runtime:
 *
 *   int main(int argc, char **argv, char **envp);
 *
 * The kernel constructs an initial stack (documented in
 * documentation/ARCHITECTURE.md) and hands control to _start, which recovers
 * argc/argv/envp from it, calls main(), and turns its return value into
 * exit(status). A program that returns from main without calling exit() still
 * terminates with a meaningful status.
 */
#ifndef ECHOS_USER_RUNTIME_H
#define ECHOS_USER_RUNTIME_H

#include <echos/types.h>

/* Implemented by every program. */
int main(int argc, char **argv, char **envp);

/* Write a NUL-terminated string to stdout (fd 1). Returns bytes written. */
int print(const char *text);

/* print() followed by a newline. */
int print_line(const char *text);

/* Decimal and hexadecimal formatting, no padding surprises. */
int print_int(int64_t value);
int print_uint(uint64_t value);
int print_hex(uint64_t value);            /* 0x + 16 digits */
int print_ptr(const void *pointer);       /* same, for addresses */

/* Value of `NAME` in envp, or NULL. Comparison is exact: "NAME=value". */
const char *getenv(const char *name);

/*
 * Auxiliary vector lookup (see <echos/abi.h> for the AT_* keys). Returns
 * `fallback` when the kernel did not provide that entry, which is how a
 * program can tell "not provided" from "provided as zero".
 */
uint64_t auxv_get(uint64_t type, uint64_t fallback);

/* Formatted output. Supports %s %c %d %u %x %p %%; no field widths. */
int printf(const char *format, ...);

#endif /* ECHOS_USER_RUNTIME_H */
