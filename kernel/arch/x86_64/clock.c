/*
 * EchOS — monotonic time.
 *
 * See <echos/clock.h> for the source selection policy. The calibration is done
 * once, with interrupts enabled, by watching the PIT tick counter advance over
 * ten ticks. That busy-wait is deliberate and bounded (100 ms at boot): there
 * is no other independent time reference available before the scheduler starts,
 * and counting cycles against the same clock being calibrated would prove
 * nothing.
 *
 * Overflow analysis: cycles_per_ms is measured in cycles per millisecond. The
 * nanoseconds expression is (delta_cycles * 1e6) / cycles_per_ms. At 3 GHz,
 * cycles_per_ms is about 3e6, so delta_cycles overflows 64 bits only after
 * about 195 years of uptime. The multiplication result is a duration in
 * nanoseconds at ms*1e6, which is within 64 bits for any realistic uptime.
 */

#include <echos/clock.h>
#include <echos/pit.h>
#include <echos/kprintf.h>
#include <echos/irq.h>
#include <echos/types.h>
#include <echos/abi.h>

static bool tsc_usable;
static bool tsc_invariant;
static uint64_t cycles_per_ms;
static uint64_t tsc_base;
static uint64_t ns_base;

static void cpuid(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c,
                  uint32_t *d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                             : "a"(leaf), "c"(0));
}

static uint64_t read_tsc(void) {
    uint32_t low, high;
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    return ((uint64_t)high << 32) | low;
}

void clock_init(void) {
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    bool has_tsc = (d & (1u << 4)) != 0;

    cpuid(0x80000000u, &a, &b, &c, &d);
    tsc_invariant = false;
    if (a >= 0x80000007u) {
        cpuid(0x80000007u, &a, &b, &c, &d);
        tsc_invariant = (d & (1u << 8)) != 0; /* non-stop / invariant TSC */
    }

    if (!has_tsc || !tsc_invariant) {
        tsc_usable = false;
        kprintf("Clock       : PIT ticks only (10 ms resolution; tsc=%s "
                "invariant=%s)\n",
                has_tsc ? "yes" : "no", tsc_invariant ? "yes" : "no");
        return;
    }

    /*
     * Calibrate over ten ticks. The loop yields the CPU with `pause`; the tick
     * counter is advanced by IRQ0, which needs interrupts on -- they are on
     * here because clock_init() runs after the boot code enables them.
     */
    uint64_t start_tick = timer_ticks();
    uint64_t start = read_tsc();
    uint64_t waited = 0;
    uint64_t spins = 0;
    while ((waited = timer_ticks() - start_tick) < 10) {
        __asm__ volatile("pause");
        if (++spins > 200000000ULL) {
            /* The timer is not advancing (interrupts are masked, or IRQ0 is
             * not reaching the CPU). Fall back instead of hanging boot. */
            tsc_usable = false;
            kprintf("Clock       : TSC calibration timed out, using PIT "
                    "ticks\n");
            return;
        }
    }
    uint64_t end = read_tsc();
    if (waited == 0 || end <= start) {
        tsc_usable = false;
        kprintf("Clock       : TSC calibration produced no cycles, using PIT "
                "ticks\n");
        return;
    }

    cycles_per_ms = (end - start) / (waited * ECHOS_TICK_MS);
    if (cycles_per_ms < 1000) {
        tsc_usable = false;
        kprintf("Clock       : TSC too slow to measure (%llu cycles/ms), "
                "using PIT ticks\n",
                cycles_per_ms);
        return;
    }

    tsc_base = end;
    ns_base = waited * ECHOS_TICK_MS * 1000000ULL;
    tsc_usable = true;
    kprintf("Clock       : invariant TSC calibrated at %llu cycles/ms "
            "(~%llu MHz), monotonic nanoseconds available\n",
            cycles_per_ms, cycles_per_ms / 1000);
}

uint64_t clock_monotonic_ns(void) {
    if (!tsc_usable) {
        return timer_ticks() * ECHOS_TICK_MS * 1000000ULL;
    }

    uint64_t now = read_tsc();
    if (now < tsc_base) {
        /* A TSC that steps backwards is not usable as a monotonic source;
         * report the last calibrated point instead of going back in time. */
        return ns_base;
    }
    return ns_base + ((now - tsc_base) * 1000000ULL) / cycles_per_ms;
}

bool clock_uses_tsc(void) {
    return tsc_usable;
}

uint64_t clock_cycles_per_ms(void) {
    return cycles_per_ms;
}

uint64_t clock_boot_ticks(void) {
    return timer_ticks();
}
