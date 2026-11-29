/* EchOS — interrupt-flag helpers for kernel critical sections */
#ifndef ECHOS_IRQ_H
#define ECHOS_IRQ_H

#include <echos/types.h>

#define IRQ_FLAG_IF (1ULL << 9) /* RFLAGS.IF: interrupts enabled */

/*
 * Single-CPU critical sections.
 *
 * The timer (IRQ0) is the only source of asynchrony in the kernel today, and
 * it is the only thing that can switch threads. Disabling interrupts for the
 * duration of a data-structure update therefore makes that update atomic.
 *
 * Both helpers use the *caller's* saved flags, so nesting is safe: an inner
 * section that was entered with interrupts already disabled leaves them
 * disabled on the way out.
 */
static inline uint64_t irq_save_disable(void) {
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static inline void irq_restore(uint64_t flags) {
    if ((flags & IRQ_FLAG_IF) != 0) {
        __asm__ volatile("sti" : : : "memory");
    }
}

#endif /* ECHOS_IRQ_H */
