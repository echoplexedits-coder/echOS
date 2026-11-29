/* EchOS — AHCI SATA controller (polled, read-only block device) */
#ifndef ECHOS_AHCI_H
#define ECHOS_AHCI_H

#include <echos/types.h>

/*
 * Find the AHCI controller on the PCI bus, bring up every implemented port
 * that has a SATA drive attached, identify the drives and register them as
 * block devices. ATAPI ports (the CD-ROM) are deliberately skipped.
 *
 * Returns true when at least one SATA disk was registered.
 */
bool ahci_init(void);

uint64_t ahci_disk_count(void);

#endif /* ECHOS_AHCI_H */
