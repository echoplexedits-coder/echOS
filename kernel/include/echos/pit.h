/* EchOS — 8253/8254 programmable interval timer (IRQ0) */
#ifndef ECHOS_PIT_H
#define ECHOS_PIT_H

#include <echos/types.h>

#define PIT_BASE_FREQUENCY 1193182u

/* Program channel 0 for the given frequency and start counting. */
void pit_init(uint32_t frequency);

/* Called from the IRQ0 handler. */
void timer_tick(void);

uint64_t timer_ticks(void);
uint32_t timer_frequency(void);

/* Milliseconds elapsed according to the tick counter. */
uint64_t timer_uptime_ms(void);

#endif /* ECHOS_PIT_H */
