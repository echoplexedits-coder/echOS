/*
 * EchOS — PCI configuration space and enumeration.
 *
 * Uses configuration mechanism #1: write the bus/slot/function/register
 * selector to port 0xCF8 and read or write the data port 0xCFC. It is the
 * only mechanism guaranteed to exist on a PC-compatible machine, and it is
 * what q35 exposes under both SeaBIOS and OVMF.
 *
 * Enumeration walks every bus and slot rather than trusting the firmware's
 * bus list. Function 0 is probed first; the rest of a multi-function device
 * is only scanned when the header type says so (bit 7), which also keeps the
 * scan from inventing devices on functions that do not decode config space.
 */

#include <echos/pci.h>
#include <echos/io.h>
#include <echos/types.h>
#include <echos/kprintf.h>

#define PCI_CONFIG_ADDRESS 0xCF8
#define PCI_CONFIG_DATA 0xCFC

#define PCI_VENDOR_ID 0x00
#define PCI_DEVICE_ID 0x02
#define PCI_REVISION_ID 0x08
#define PCI_PROG_IF 0x09
#define PCI_SUBCLASS 0x0A
#define PCI_CLASS 0x0B
#define PCI_HEADER_TYPE 0x0E

#define PCI_NO_DEVICE 0xFFFF

static struct pci_device devices[PCI_MAX_DEVICES];
static uint64_t device_count;
static uint64_t stored_count;

static uint32_t address_register(struct pci_address address, uint8_t offset) {
    return 0x80000000u |
           ((uint32_t)address.bus << 16) |
           ((uint32_t)address.slot << 11) |
           ((uint32_t)address.function << 8) |
           (uint32_t)(offset & 0xFC);
}

uint32_t pci_config_read32(struct pci_address address, uint8_t offset) {
    outl(PCI_CONFIG_ADDRESS, address_register(address, offset));
    return inl(PCI_CONFIG_DATA);
}

uint16_t pci_config_read16(struct pci_address address, uint8_t offset) {
    uint32_t value = pci_config_read32(address, (uint8_t)(offset & 0xFC));
    return (uint16_t)(value >> ((offset & 2) * 8));
}

uint8_t pci_config_read8(struct pci_address address, uint8_t offset) {
    uint32_t value = pci_config_read32(address, (uint8_t)(offset & 0xFC));
    return (uint8_t)(value >> ((offset & 3) * 8));
}

void pci_config_write32(struct pci_address address, uint8_t offset, uint32_t value) {
    outl(PCI_CONFIG_ADDRESS, address_register(address, offset));
    outl(PCI_CONFIG_DATA, value);
}

#define PCI_BAR_BASE 0x10
#define PCI_INTERRUPT_LINE 0x3C
#define PCI_INTERRUPT_PIN 0x3D

void pci_read_bars(struct pci_address address, struct pci_device *device) {
    uint8_t header_type = device->header_type & 0x7F;
    uint8_t bar_count = 0;
    if (header_type == 0) {
        bar_count = 6;
    } else if (header_type == 1) {
        bar_count = 2;
    }
    device->bar_count = bar_count;

    for (uint8_t i = 0; i < bar_count; i++) {
        uint8_t offset = (uint8_t)(PCI_BAR_BASE + i * 4);
        uint32_t bar = pci_config_read32(address, offset);

        device->bars[i].base = 0;
        device->bars[i].size = 0;
        device->bars[i].is_io = false;
        device->bars[i].is_64bit = false;
        device->bars[i].prefetchable = false;

        if (bar == 0) {
            continue;
        }

        if (bar & 0x01) {
            /* I/O space BAR */
            device->bars[i].is_io = true;
            device->bars[i].base = bar & 0xFFFFFFFC;
            /* Size detection */
            pci_config_write32(address, offset, 0xFFFFFFFF);
            uint32_t size_mask = pci_config_read32(address, offset);
            pci_config_write32(address, offset, bar);
            if (size_mask != 0) {
                size_mask &= 0xFFFFFFFC;
                device->bars[i].size = (~size_mask) + 1;
            }
        } else {
            /* Memory space BAR */
            device->bars[i].prefetchable = (bar & 0x08) != 0;
            uint8_t bar_type = (bar >> 1) & 0x03;
            if (bar_type == 2) {
                /* 64-bit BAR */
                device->bars[i].is_64bit = true;
                uint32_t bar_hi = pci_config_read32(address, (uint8_t)(offset + 4));
                device->bars[i].base = ((uint64_t)bar_hi << 32) | (bar & 0xFFFFFFF0);
                /* Size detection */
                pci_config_write32(address, offset, 0xFFFFFFFF);
                pci_config_write32(address, (uint8_t)(offset + 4), 0xFFFFFFFF);
                uint32_t size_lo = pci_config_read32(address, offset);
                uint32_t size_hi = pci_config_read32(address, (uint8_t)(offset + 4));
                pci_config_write32(address, offset, bar);
                pci_config_write32(address, (uint8_t)(offset + 4), bar_hi);
                uint64_t size_mask = ((uint64_t)size_hi << 32) | (size_lo & 0xFFFFFFF0);
                if (size_mask != 0) {
                    device->bars[i].size = (~size_mask) + 1;
                }
                i++; /* skip next BAR (consumed by 64-bit) */
            } else {
                device->bars[i].base = bar & 0xFFFFFFF0;
                /* Size detection */
                pci_config_write32(address, offset, 0xFFFFFFFF);
                uint32_t size_mask = pci_config_read32(address, offset);
                pci_config_write32(address, offset, bar);
                size_mask &= 0xFFFFFFF0;
                if (size_mask != 0) {
                    device->bars[i].size = (~size_mask) + 1;
                }
            }
        }
    }

    /* Read interrupt info */
    device->interrupt_line = pci_config_read8(address, PCI_INTERRUPT_LINE);
    device->interrupt_pin = pci_config_read8(address, PCI_INTERRUPT_PIN);
}

static void record_device(struct pci_address address) {
    uint16_t vendor = (uint16_t)pci_config_read32(address, PCI_VENDOR_ID);
    if (vendor == PCI_NO_DEVICE) {
        return;
    }
    device_count++;

    if (stored_count >= PCI_MAX_DEVICES) {
        return; /* count it, but keep the fixed table bounded */
    }

    struct pci_device *device = &devices[stored_count++];
    device->vendor_id = vendor;
    device->device_id =
        (uint16_t)(pci_config_read32(address, PCI_DEVICE_ID) >> 16);
    device->bus = address.bus;
    device->slot = address.slot;
    device->function = address.function;
    device->revision = pci_config_read8(address, PCI_REVISION_ID);
    device->prog_if = pci_config_read8(address, PCI_PROG_IF);
    device->subclass = pci_config_read8(address, PCI_SUBCLASS);
    device->class_code = pci_config_read8(address, PCI_CLASS);
    device->header_type = pci_config_read8(address, PCI_HEADER_TYPE);
    device->bar_count = 0;
    device->interrupt_line = 0;
    device->interrupt_pin = 0;

    /* Read BARs and interrupt info */
    pci_read_bars(address, device);
}

bool pci_init(void) {
    device_count = 0;
    stored_count = 0;

    uint64_t buses = 0;
    for (uint32_t bus = 0; bus < 256; bus++) {
        bool bus_has_device = false;

        for (uint32_t slot = 0; slot < 32; slot++) {
            struct pci_address address = {
                .bus = (uint8_t)bus,
                .slot = (uint8_t)slot,
                .function = 0,
            };
            uint16_t vendor = (uint16_t)pci_config_read32(address, PCI_VENDOR_ID);
            if (vendor == PCI_NO_DEVICE) {
                continue;
            }

            bus_has_device = true;
            record_device(address);

            uint8_t header_type = pci_config_read8(address, PCI_HEADER_TYPE);
            if ((header_type & 0x80) != 0) {
                for (uint32_t function = 1; function < 8; function++) {
                    address.function = (uint8_t)function;
                    record_device(address);
                }
            }
        }

        if (bus_has_device) {
            buses++;
        }
    }

    kprintf("PCI         : %llu devices on %llu bus(es), config mechanism #1\n",
            device_count, buses);
    return device_count != 0;
}

uint64_t pci_device_count(void) {
    return device_count;
}

const struct pci_device *pci_device_at(uint64_t index) {
    if (index >= stored_count) {
        return NULL;
    }
    return &devices[index];
}

const struct pci_device *pci_find_class(uint8_t class_code, uint8_t subclass) {
    for (uint64_t i = 0; i < stored_count; i++) {
        if (devices[i].class_code == class_code &&
            devices[i].subclass == subclass) {
            return &devices[i];
        }
    }
    return NULL;
}

void pci_print_devices(void) {
    kprintf("PCI devices: %llu total\n", device_count);
    for (uint64_t i = 0; i < stored_count; i++) {
        const struct pci_device *d = &devices[i];
        kprintf("  %02x:%02x.%x %04x:%04x class %02x%02x progif %02x rev %02x\n",
                d->bus, d->slot, d->function,
                d->vendor_id, d->device_id,
                d->class_code, d->subclass, d->prog_if, d->revision);
        for (uint8_t b = 0; b < d->bar_count; b++) {
            if (d->bars[b].base == 0 && d->bars[b].size == 0) {
                continue;
            }
            kprintf("    BAR%d: %p size %llu %s%s%s\n",
                    b, (void *)d->bars[b].base, d->bars[b].size,
                    d->bars[b].is_io ? "IO" : "MEM",
                    d->bars[b].is_64bit ? "64" : "",
                    d->bars[b].prefetchable ? " prefetchable" : "");
        }
        if (d->interrupt_pin != 0) {
            kprintf("    IRQ: pin %u line %u\n", d->interrupt_pin, d->interrupt_line);
        }
    }
}
