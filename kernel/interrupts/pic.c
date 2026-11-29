/*
 * EchOS — 8259A programmable interrupt controller.
 *
 * Firmware leaves the PICs mapped over vectors 0x08-0x0F and 0x70-0x77,
 * which collide with CPU exceptions. We remap them to 0x20-0x2F, mask every
 * line and then unmask only the timer (IRQ0).
 */

#include <echos/pic.h>
#include <echos/types.h>
#include <echos/io.h>

#define PIC1_COMMAND 0x20
#define PIC1_DATA    0x21
#define PIC2_COMMAND 0xA0
#define PIC2_DATA    0xA1

#define ICW1_ICW4      0x01
#define ICW1_SINGLE    0x02
#define ICW1_INTERVAL4 0x04
#define ICW1_LEVEL     0x08
#define ICW1_INIT      0x10

#define ICW4_8086      0x01
#define ICW4_AUTO_EOI  0x02
#define ICW4_BUF_SLAVE 0x08
#define ICW4_BUF_MASTER 0x0C
#define ICW4_SFNM      0x10

#define PIC_EOI        0x20

void pic_remap(uint8_t master_offset, uint8_t slave_offset) {
    uint8_t master_mask = inb(PIC1_DATA);
    uint8_t slave_mask  = inb(PIC2_DATA);

    outb(PIC1_COMMAND, ICW1_INIT | ICW1_ICW4); /* start init, expect ICW4 */
    io_wait();
    outb(PIC2_COMMAND, ICW1_INIT | ICW1_ICW4);
    io_wait();

    outb(PIC1_DATA, master_offset);            /* ICW2: master vector base */
    io_wait();
    outb(PIC2_DATA, slave_offset);             /* ICW2: slave vector base  */
    io_wait();

    outb(PIC1_DATA, 4);                        /* ICW3: slave on IRQ2 */
    io_wait();
    outb(PIC2_DATA, 2);                        /* ICW3: slave cascade identity */
    io_wait();

    outb(PIC1_DATA, ICW4_8086);                /* ICW4: 8086 mode */
    io_wait();
    outb(PIC2_DATA, ICW4_8086);
    io_wait();

    outb(PIC1_DATA, master_mask);
    outb(PIC2_DATA, slave_mask);
}

void pic_set_mask(uint16_t mask) {
    outb(PIC1_DATA, (uint8_t)(mask & 0xFF));
    outb(PIC2_DATA, (uint8_t)((mask >> 8) & 0xFF));
}

uint16_t pic_get_mask(void) {
    return (uint16_t)(inb(PIC1_DATA) | ((uint16_t)inb(PIC2_DATA) << 8));
}

void pic_unmask(uint8_t irq) {
    if (irq >= 16) {
        return;
    }
    pic_set_mask((uint16_t)(pic_get_mask() & ~(1u << irq)));
}

void pic_mask(uint8_t irq) {
    if (irq >= 16) {
        return;
    }
    pic_set_mask((uint16_t)(pic_get_mask() | (1u << irq)));
}

void pic_send_eoi(uint8_t irq) {
    if (irq >= 8) {
        outb(PIC2_COMMAND, PIC_EOI);
    }
    outb(PIC1_COMMAND, PIC_EOI);
}

void pic_disable(void) {
    pic_set_mask(0xFFFF);
}

void pic_init(void) {
    pic_remap(PIC_MASTER_VECTOR, PIC_SLAVE_VECTOR);
    /* Mask everything except IRQ0 (the PIT). */
    pic_set_mask(0xFFFE);
}
