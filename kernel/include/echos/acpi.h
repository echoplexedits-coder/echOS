/* EchOS — ACPI table discovery (RSDP, XSDT/RSDT, MADT, MCFG) */
#ifndef ECHOS_ACPI_H
#define ECHOS_ACPI_H

#include <echos/types.h>

/*
 * Walk the ACPI tables Limine's RSDP points at. Each table is mapped through
 * the VMM device window before it is read, so the firmware's low-memory
 * tables do not depend on the HHDM covering reserved regions.
 *
 * Returns false when no valid RSDP/root table could be read; the reason is
 * logged. A missing optional table (MADT/MCFG) only removes information, it
 * does not fail initialisation.
 */
bool acpi_init(void);

uint64_t acpi_table_count(void);
uint64_t acpi_cpu_count(void);
uint64_t acpi_enabled_cpu_count(void);
uint64_t acpi_ioapic_count(void);
uint64_t acpi_local_apic_address(void);

#endif /* ECHOS_ACPI_H */
