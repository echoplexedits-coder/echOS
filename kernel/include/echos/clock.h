/* EchOS — monotonic clock sources (Milestone 11) */
#ifndef ECHOS_CLOCK_H
#define ECHOS_CLOCK_H

#include <echos/types.h>

/*
 * Two clock sources, chosen by what the CPU actually reports:
 *
 *   - The invariant TSC, when CPUID says it exists and is invariant (constant
 *     rate across P-states). It is calibrated against the PIT once at boot by
 *     measuring how many cycles pass over ten timer ticks, then read directly
 *     for nanosecond-resolution monotonic time.
 *
 *   - The PIT tick counter otherwise. It advances every 10 ms, so time is
 *     reported at 10 ms resolution. It is still monotonic, never steps back,
 *     and needs no calibration.
 *
 * There is no wall clock: the kernel has no RTC driver, and clock_gettime()
 * refuses ECHOS_CLOCK_REALTIME instead of pretending the epoch is known.
 *
 * Both sources are read-only and take no locks: the TSC is a register and the
 * tick counter is a single volatile word updated by IRQ0.
 */

/* Detect and calibrate. Call after the PIT is running with interrupts on. */
void clock_init(void);

/* Monotonic nanoseconds since boot. Never decreases. */
uint64_t clock_monotonic_ns(void);

/* True when the nanoseconds above come from the TSC rather than 10 ms ticks. */
bool clock_uses_tsc(void);

/* Calibrated TSC cycles per millisecond (0 when the TSC is not used). */
uint64_t clock_cycles_per_ms(void);

/* Boot tick count, the coarse source, exposed for diagnostics. */
uint64_t clock_boot_ticks(void);

#endif /* ECHOS_CLOCK_H */
