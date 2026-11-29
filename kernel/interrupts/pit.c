/*
 * EchOS — 8253/8254 programmable interval timer, channel 0.
 *
 * Channel 0 is wired to IRQ0. We run it in mode 3 (square wave) with the
 * slowest valid divisor reduction: divisor = 1193182 / frequency.
 */

#include <echos/pit.h>
#include <echos/types.h>
#include <echos/io.h>

#define PIT_CHANNEL0   0x40
#define PIT_COMMAND    0x43

#define PIT_MODE_RATE_GENERATOR 0x04
#define PIT_MODE_SQUARE_WAVE    0x06
#define PIT_ACCESS_LOHI         0x30
#define PIT_CHANNEL0_SELECT     0x00

static volatile uint64_t ticks;
static volatile uint32_t tick_frequency = 100;

void pit_init(uint32_t frequency) {
    if (frequency == 0) {
        frequency = 100;
    }

    uint32_t divisor = PIT_BASE_FREQUENCY / frequency;
    if (divisor == 0) {
        divisor = 1;
    }
    if (divisor > 0xFFFF) {
        divisor = 0xFFFF;
    }

    tick_frequency = PIT_BASE_FREQUENCY / divisor;
    ticks = 0;

    outb(PIT_COMMAND,
         (uint8_t)(PIT_CHANNEL0_SELECT | PIT_ACCESS_LOHI |
                   PIT_MODE_SQUARE_WAVE | 0x00 /* binary */));
    outb(PIT_CHANNEL0, (uint8_t)(divisor & 0xFF));
    outb(PIT_CHANNEL0, (uint8_t)((divisor >> 8) & 0xFF));
}

void timer_tick(void) {
    ticks++;
}

uint64_t timer_ticks(void) {
    return ticks;
}

uint32_t timer_frequency(void) {
    return tick_frequency;
}

uint64_t timer_uptime_ms(void) {
    uint32_t frequency = tick_frequency;
    if (frequency == 0) {
        return 0;
    }
    return (ticks * 1000) / frequency;
}
