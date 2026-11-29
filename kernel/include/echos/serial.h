/* EchOS — 16550 UART (COM1) serial console */
#ifndef ECHOS_SERIAL_H
#define ECHOS_SERIAL_H

#include <echos/types.h>

#define ECHOS_SERIAL_COM1 0x3F8

/* Program COM1 for 115200 8N1 and enable the FIFO. Idempotent. */
void serial_init(void);
/* Write one character. '\n' is expanded to CRLF. */
void serial_putc(char c);
void serial_write(const char *text);
/* False when no working UART was detected at COM1. */
bool serial_present(void);

#endif /* ECHOS_SERIAL_H */
