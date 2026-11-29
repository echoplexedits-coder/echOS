/* EchOS — fatal error handling */
#ifndef ECHOS_PANIC_H
#define ECHOS_PANIC_H

/* Print a diagnostic, stop the CPU and never return. */
__attribute__((noreturn)) void panic(const char *message);

#endif /* ECHOS_PANIC_H */
