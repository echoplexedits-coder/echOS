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
