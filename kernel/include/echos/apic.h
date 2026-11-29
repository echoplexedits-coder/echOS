/* EchOS — local APIC (xAPIC MMIO) enablement */
#ifndef ECHOS_APIC_H
#define ECHOS_APIC_H

#include <echos/types.h>

/*
 * Bring the local APIC up in virtual-wire mode so that 8259 PIC interrupts
 * (LINT0, ExtINT) reach the CPU. Limine masks every LVT entry on entry, so
 * without this the PIC raises IRQ0 into an IRR bit that is never serviced.
 *
 * The APIC's physical page is outside the HHDM, so it is mapped through the
 * VMM's device window (vmm_map_mmio). Returns false when the CPU reports no
 * APIC or the page cannot be mapped.
 */
bool apic_init(void);

/* True when apic_init() succeeded and MMIO access is usable. */
bool apic_available(void);

/* Signal end-of-interrupt to the local APIC (used for ExtINT deliveries). */
void apic_send_eoi(void);

/* Local APIC ID of the bootstrap processor. */
uint32_t apic_id(void);

#endif /* ECHOS_APIC_H */
