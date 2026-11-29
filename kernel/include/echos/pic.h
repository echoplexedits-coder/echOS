/* EchOS — 8259A programmable interrupt controller */
#ifndef ECHOS_PIC_H
#define ECHOS_PIC_H

#include <echos/types.h>

#define PIC_MASTER_VECTOR 0x20
#define PIC_SLAVE_VECTOR  0x28

/* Remap IRQ0-15 to vectors 0x20-0x2F, mask everything, unmask IRQ0. */
void pic_init(void);
void pic_remap(uint8_t master_offset, uint8_t slave_offset);
void pic_set_mask(uint16_t mask);
uint16_t pic_get_mask(void);

/* Open or close one IRQ line. IRQ2 (the slave cascade) must be open before
 * any IRQ8-15 can reach the CPU. */
void pic_unmask(uint8_t irq);
void pic_mask(uint8_t irq);
void pic_send_eoi(uint8_t irq);
void pic_disable(void);

#endif /* ECHOS_PIC_H */
