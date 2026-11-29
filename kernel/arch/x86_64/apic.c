/*
 * EchOS — local APIC bring-up (xAPIC, memory mapped).
 *
 * The 8259 PIC reaches the processor through LINT0 in ExtINT ("virtual wire")
 * mode. Limine's entry state masks every LVT entry, so a PIC interrupt would
 * sit pending in the PIC's IRR forever. This module enables the APIC, clears
 * the task priority register and installs LINT0 as an unmasked ExtINT input.
 *
 * The APIC's physical page is not in the HHDM, so it is mapped into the
 * VMM's uncached device window.
 */

#include <echos/apic.h>
#include <echos/types.h>
#include <echos/kprintf.h>
#include <echos/vmm.h>

#define IA32_APIC_BASE_MSR 0x1Bu
#define APIC_BASE_ENABLE   (1ULL << 11)
#define APIC_BASE_X2APIC   (1ULL << 10)
#define APIC_BASE_ADDR     0x000FFFFFFFFFF000ULL

/* Register offsets (byte offsets from the APIC base). */
#define APIC_REG_ID        0x020
#define APIC_REG_TPR       0x080
#define APIC_REG_EOI       0x0B0
#define APIC_REG_SVR       0x0F0
#define APIC_REG_LVT_LINT0 0x350
#define APIC_REG_LVT_LINT1 0x360

#define APIC_DELIVERY_EXTINT 0x700  /* delivery mode 0b111, vector 0 */
#define APIC_DELIVERY_NMI    0x400  /* delivery mode 0b100 */
#define APIC_LVT_MASKED      0x10000
#define APIC_SVR_ENABLE      0x100
#define APIC_SPURIOUS_VECTOR 0xFF

/* The APIC register page is one 4 KiB page. */
#define APIC_PAGE_SIZE 0x1000

static volatile uint32_t *apic_regs;
static bool apic_ok;

static uint64_t read_msr(uint32_t msr) {
    uint32_t low;
    uint32_t high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return ((uint64_t)high << 32) | low;
}

static void write_msr(uint32_t msr, uint64_t value) {
    uint32_t low  = (uint32_t)(value & 0xFFFFFFFF);
    uint32_t high = (uint32_t)(value >> 32);
    __asm__ volatile("wrmsr" : : "c"(msr), "a"(low), "d"(high));
}

static uint32_t apic_read(uint32_t offset) {
    return apic_regs[offset / 4];
}

static void apic_write(uint32_t offset, uint32_t value) {
    apic_regs[offset / 4] = value;
    __asm__ volatile("" : : : "memory"); /* keep the store ordered */
}

bool apic_init(void) {
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;

    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if ((d & (1u << 9)) == 0) {
        return false; /* no local APIC reported by CPUID */
    }

    uint64_t base = read_msr(IA32_APIC_BASE_MSR);

    /* MMIO access needs xAPIC mode; drop x2APIC if firmware left it on. */
    if (base & APIC_BASE_X2APIC) {
        write_msr(IA32_APIC_BASE_MSR, base & ~APIC_BASE_X2APIC);
        base = read_msr(IA32_APIC_BASE_MSR);
    }
    if ((base & APIC_BASE_ENABLE) == 0) {
        write_msr(IA32_APIC_BASE_MSR, base | APIC_BASE_ENABLE);
        base = read_msr(IA32_APIC_BASE_MSR);
    }

    uint64_t physical = base & APIC_BASE_ADDR;
    uint64_t virtual = vmm_map_mmio(physical, APIC_PAGE_SIZE);
    if (virtual == 0) {
        return false;
    }
    apic_regs = (volatile uint32_t *)virtual;

    /* Enable the APIC, give it a spurious vector, accept every priority. */
    apic_write(APIC_REG_SVR, APIC_SVR_ENABLE | APIC_SPURIOUS_VECTOR);
    apic_write(APIC_REG_TPR, 0);

    /* LINT0: ExtINT, unmasked - this is the virtual-wire PIC input. */
    apic_write(APIC_REG_LVT_LINT0, APIC_DELIVERY_EXTINT);

    /* LINT1: NMI, masked (we do not want a second, unpredictable NMI path). */
    apic_write(APIC_REG_LVT_LINT1, APIC_DELIVERY_NMI | APIC_LVT_MASKED);

    /* Clear any stale in-service state from firmware. */
    apic_write(APIC_REG_EOI, 0);

    apic_ok = true;
    return true;
}

bool apic_available(void) {
    return apic_ok;
}

void apic_send_eoi(void) {
    if (apic_ok) {
        apic_write(APIC_REG_EOI, 0);
    }
}

uint32_t apic_id(void) {
    if (!apic_ok) {
        return 0;
    }
    return apic_read(APIC_REG_ID) >> 24;
}
