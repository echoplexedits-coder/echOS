/*
 * EchOS — 16550-compatible UART driver (COM1, polled).
 *
 * Polled output is intentional: interrupt-driven serial needs the IDT and
 * IRQ routing that arrive in Milestone 3.
 */

#include <echos/serial.h>
#include <echos/io.h>

#define REG_DATA         (ECHOS_SERIAL_COM1 + 0)
#define REG_IER          (ECHOS_SERIAL_COM1 + 1)
#define REG_FIFO_CTRL    (ECHOS_SERIAL_COM1 + 2)
#define REG_LINE_CTRL    (ECHOS_SERIAL_COM1 + 3)
#define REG_MODEM_CTRL   (ECHOS_SERIAL_COM1 + 4)
#define REG_LINE_STATUS  (ECHOS_SERIAL_COM1 + 5)

#define LSR_THR_EMPTY 0x20
#define TX_TIMEOUT    1000000

static bool uart_ok;

void serial_init(void) {
    outb(REG_IER, 0x00);        /* disable interrupts                 */
    outb(REG_LINE_CTRL, 0x80);  /* enable DLAB                        */
    outb(REG_DATA, 0x01);       /* divisor low  (115200 baud)         */
    outb(REG_IER, 0x00);        /* divisor high                       */
    outb(REG_LINE_CTRL, 0x03);  /* 8 bits, no parity, one stop bit    */
    outb(REG_FIFO_CTRL, 0xC7);  /* enable + clear FIFOs, 14-byte trig */
    outb(REG_MODEM_CTRL, 0x1E); /* loopback for the self test         */
    outb(REG_DATA, 0xAE);
    uart_ok = (inb(REG_DATA) == 0xAE);
    outb(REG_MODEM_CTRL, 0x0B); /* DTR + RTS + OUT2                   */

    for (int i = 0; i < 16; i++) {
        (void)inb(REG_LINE_STATUS);
    }
}

bool serial_present(void) {
    return uart_ok;
}

void serial_putc(char c) {
    if (c == '\n') {
        serial_putc('\r');
    }
    for (uint32_t guard = 0; guard < TX_TIMEOUT; guard++) {
        if (inb(REG_LINE_STATUS) & LSR_THR_EMPTY) {
            break;
        }
    }
    outb(REG_DATA, (uint8_t)c);
}

void serial_write(const char *text) {
    if (text == NULL) {
        return;
    }
    while (*text != '\0') {
        serial_putc(*text++);
    }
}
