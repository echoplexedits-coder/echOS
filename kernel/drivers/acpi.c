/*
 * EchOS — ACPI table discovery.
 *
 * The firmware describes the machine in ACPI tables. The kernel only needs a
 * few of them now, but it needs them honestly: the RSDP is validated by
 * checksum, the root table by signature and checksum, and the MADT is parsed
 * entry by entry with its length field rather than by assuming offsets.
 *
 * Tables are mapped through vmm_map_mmio(): on BIOS the RSDP usually sits in
 * the 0xE0000-0xFFFFF region, which the HHDM deliberately does not
 * direct-map (it is reserved memory, not usable RAM).
 */

#include <echos/acpi.h>
#include <echos/bootinfo.h>
#include <echos/vmm.h>
#include <echos/types.h>
#include <echos/kprintf.h>

#define ACPI_SIGNATURE_LENGTH 4
#define ACPI_MAX_TABLES 64
#define ACPI_MAX_TABLE_LENGTH (1024ULL * 1024)

struct acpi_rsdp {
    char signature[8];
    uint8_t checksum;
    char oem_id[6];
    uint8_t revision;
    uint32_t rsdt_address;
    uint32_t length;
    uint64_t xsdt_address;
    uint8_t extended_checksum;
    uint8_t reserved[3];
} __attribute__((packed));

struct acpi_table_header {
    char signature[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oem_id[6];
    char oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __attribute__((packed));

struct acpi_madt {
    struct acpi_table_header header;
    uint32_t local_apic_address;
    uint32_t flags;
    /* entry records follow */
} __attribute__((packed));

struct acpi_madt_entry {
    uint8_t type;
    uint8_t length;
} __attribute__((packed));

struct acpi_mcfg_allocation {
    uint64_t base_address;
    uint16_t pci_segment;
    uint8_t start_bus;
    uint8_t end_bus;
    uint32_t reserved;
} __attribute__((packed));

static uint64_t table_count;
static uint64_t cpu_count;
static uint64_t enabled_cpu_count;
static uint64_t ioapic_count;
static uint64_t local_apic_address;

static bool bytes_equal(const char *left, const char *right, uint64_t length) {
    for (uint64_t i = 0; i < length; i++) {
        if (left[i] != right[i]) {
            return false;
        }
    }
    return true;
}

static bool checksum_valid(const void *data, uint64_t length) {
    const uint8_t *bytes = data;
    uint8_t sum = 0;
    for (uint64_t i = 0; i < length; i++) {
        sum = (uint8_t)(sum + bytes[i]);
    }
    return sum == 0;
}

static bool signature_printable(const char *signature) {
    for (uint64_t i = 0; i < ACPI_SIGNATURE_LENGTH; i++) {
        char c = signature[i];
        if (c < 0x20 || c > 0x7E) {
            return false;
        }
    }
    return true;
}

/* Map `length` bytes of a physical address into the device window. */
static const void *map_physical(uint64_t physical, uint64_t length) {
    if (length == 0 || length > ACPI_MAX_TABLE_LENGTH) {
        return NULL;
    }
    uint64_t base = physical & ~(VMM_PAGE_SIZE - 1);
    uint64_t offset = physical & (VMM_PAGE_SIZE - 1);
    uint64_t virtual = vmm_map_mmio(base, offset + length);
    if (virtual == 0) {
        return NULL;
    }
    /* vmm_map_mmio() maps `base`; the table may start part-way into the page. */
    return (const void *)(virtual + offset);
}

/* Read and validate one table's header, returning the whole mapped table. */
static const struct acpi_table_header *map_table(uint64_t physical,
                                                 uint64_t *mapped_size) {
    const struct acpi_table_header *header =
        map_physical(physical, sizeof(*header));
    if (header == NULL) {
        return NULL;
    }
    if (header->length < sizeof(*header) || header->length > ACPI_MAX_TABLE_LENGTH) {
        return NULL;
    }

    /* Reuse the header mapping when the whole table fits in its page. */
    uint64_t page_remaining =
        VMM_PAGE_SIZE - (physical & (VMM_PAGE_SIZE - 1));
    const struct acpi_table_header *table = header;
    if (header->length > page_remaining) {
        table = map_physical(physical, header->length);
        if (table == NULL) {
            return NULL;
        }
    }
    if (!checksum_valid(table, table->length)) {
        return NULL;
    }
    if (mapped_size != NULL) {
        *mapped_size = table->length;
    }
    return table;
}

static void parse_madt(const struct acpi_table_header *table) {
    if (table->length < sizeof(struct acpi_madt)) {
        return;
    }
    const struct acpi_madt *madt = (const struct acpi_madt *)table;
    local_apic_address = madt->local_apic_address;

    uint64_t offset = sizeof(struct acpi_madt);
    while (offset + sizeof(struct acpi_madt_entry) <= table->length) {
        const struct acpi_madt_entry *entry =
            (const struct acpi_madt_entry *)((const uint8_t *)table + offset);
        if (entry->length < sizeof(*entry) || offset + entry->length > table->length) {
            break; /* malformed: stop instead of walking off the table */
        }

        if (entry->type == 0 && entry->length >= 8) {
            /* Processor local APIC: flags bit 0 says the core is usable. */
            uint32_t flags;
            const uint8_t *raw = (const uint8_t *)entry;
            flags = (uint32_t)raw[4] | ((uint32_t)raw[5] << 8) |
                    ((uint32_t)raw[6] << 16) | ((uint32_t)raw[7] << 24);
            cpu_count++;
            if ((flags & 1u) != 0) {
                enabled_cpu_count++;
            }
        } else if (entry->type == 1 && entry->length >= 12) {
            ioapic_count++;
        }

        offset += entry->length;
    }
}

bool acpi_init(void) {
    table_count = 0;
    cpu_count = 0;
    enabled_cpu_count = 0;
    ioapic_count = 0;
    local_apic_address = 0;

    if (rsdp_request.response == NULL ||
        rsdp_request.response->address == NULL) {
        kprintf("ACPI        : no RSDP from the bootloader\n");
        return false;
    }

    uint64_t hhdm = hhdm_request.response != NULL
                        ? hhdm_request.response->offset
                        : 0;
    uint64_t rsdp_virtual = (uint64_t)rsdp_request.response->address;
    uint64_t rsdp_physical =
        (hhdm != 0 && rsdp_virtual >= hhdm) ? rsdp_virtual - hhdm : rsdp_virtual;

    const struct acpi_rsdp *rsdp = map_physical(rsdp_physical, sizeof(*rsdp));
    if (rsdp == NULL ||
        !bytes_equal(rsdp->signature, "RSD PTR ", 8) ||
        !checksum_valid(rsdp, 20)) {
        kprintf("ACPI        : RSDP missing or failed its checksum\n");
        return false;
    }

    bool use_xsdt = rsdp->revision >= 2 && rsdp->xsdt_address != 0;
    uint64_t root_physical = use_xsdt ? rsdp->xsdt_address : rsdp->rsdt_address;
    const char *root_name = use_xsdt ? "XSDT" : "RSDT";

    if (use_xsdt) {
        if (rsdp->length < sizeof(*rsdp) || rsdp->length > 1024) {
            kprintf("ACPI        : RSDP length %u is implausible\n",
                    (unsigned)rsdp->length);
            return false;
        }
        const struct acpi_rsdp *full = map_physical(rsdp_physical, rsdp->length);
        if (full == NULL || !checksum_valid(full, rsdp->length)) {
            kprintf("ACPI        : RSDP extended checksum failed\n");
            return false;
        }
    }

    uint64_t root_size = 0;
    const struct acpi_table_header *root = map_table(root_physical, &root_size);
    if (root == NULL || !bytes_equal(root->signature, root_name, 4)) {
        kprintf("ACPI        : %s missing or invalid\n", root_name);
        return false;
    }

    uint64_t entry_size = use_xsdt ? 8 : 4;
    uint64_t entries = (root_size - sizeof(*root)) / entry_size;
    if (entries > ACPI_MAX_TABLES) {
        entries = ACPI_MAX_TABLES;
    }

    char list[ACPI_MAX_TABLES * 5 + 1];
    uint64_t list_length = 0;
    uint64_t madt_physical = 0;
    uint64_t mcfg_physical = 0;

    for (uint64_t i = 0; i < entries; i++) {
        uint64_t entry;
        if (use_xsdt) {
            entry = ((const uint64_t *)((const uint8_t *)root + sizeof(*root)))[i];
        } else {
            entry = ((const uint32_t *)((const uint8_t *)root + sizeof(*root)))[i];
        }
        if (entry == 0) {
            continue;
        }

        const struct acpi_table_header *table = map_table(entry, NULL);
        if (table == NULL || !signature_printable(table->signature)) {
            continue;
        }
        table_count++;

        if (bytes_equal(table->signature, "APIC", 4)) {
            madt_physical = entry;
        } else if (bytes_equal(table->signature, "MCFG", 4)) {
            mcfg_physical = entry;
        }

        /* Keep the list short enough for the 80-column text console. */
        if (list_length + 5 <= ACPI_MAX_TABLES * 5 && table_count <= 8) {
            for (uint64_t c = 0; c < 4; c++) {
                list[list_length++] = table->signature[c];
            }
            list[list_length++] = ' ';
        }
    }
    list[list_length] = '\0';

    kprintf("ACPI        : RSDP rev %u (%s) at %p, %llu tables\n",
            (unsigned)rsdp->revision, root_name, (void *)rsdp_physical,
            table_count);
    kprintf("ACPI tables : %s\n", list_length != 0 ? list : "none readable");

    if (madt_physical != 0) {
        const struct acpi_table_header *madt = map_table(madt_physical, NULL);
        if (madt != NULL) {
            parse_madt(madt);
            kprintf("ACPI APIC   : %llu CPU(s), %llu enabled, %llu I/O APIC, "
                    "local APIC %p\n",
                    cpu_count, enabled_cpu_count, ioapic_count,
                    (void *)local_apic_address);
        }
    } else {
        kprintf("ACPI APIC   : MADT not present\n");
    }

    if (mcfg_physical != 0) {
        uint64_t mcfg_size = 0;
        const struct acpi_table_header *mcfg =
            map_table(mcfg_physical, &mcfg_size);
        /* The MCFG header is followed by 8 reserved bytes, then the
         * allocation records. */
        uint64_t allocation_offset = sizeof(struct acpi_table_header) + 8;
        if (mcfg != NULL &&
            mcfg_size >= allocation_offset + sizeof(struct acpi_mcfg_allocation)) {
            const struct acpi_mcfg_allocation *allocation =
                (const struct acpi_mcfg_allocation *)((const uint8_t *)mcfg +
                                                      allocation_offset);
            uint64_t segments =
                (mcfg_size - allocation_offset) / sizeof(*allocation);
            kprintf("ACPI MCFG   : ECAM base %p, %llu segment(s)\n",
                    (void *)allocation->base_address, segments);
        }
    }

    return true;
}

uint64_t acpi_table_count(void) {
    return table_count;
}

uint64_t acpi_cpu_count(void) {
    return cpu_count;
}

uint64_t acpi_enabled_cpu_count(void) {
    return enabled_cpu_count;
}

uint64_t acpi_ioapic_count(void) {
    return ioapic_count;
}

uint64_t acpi_local_apic_address(void) {
    return local_apic_address;
}
