/*
 * EchOS — AHCI SATA controller.
 *
 * Finds the AHCI function on the PCI bus, maps its HBA registers into the
 * VMM device window, brings up every implemented port that has a SATA drive,
 * and registers each drive as a block device. Commands are issued one at a
 * time and polled: the kernel has no interrupt-driven block layer yet, and
 * polled commands are the smallest honest implementation.
 *
 * Reads use READ DMA EXT (0x25) and writes WRITE DMA EXT (0x35), one sector
 * per command, through the controller's single DMA buffer. FLUSH CACHE EXT
 * (0xE7) backs block_flush(). Each command polls PORT_CI with a bounded
 * iteration count and reports failure instead of looping forever.
 *
 * ATAPI ports (the QEMU CD-ROM) are detected by signature and skipped; this
 * driver speaks ATA only.
 */

#include <echos/ahci.h>
#include <echos/block.h>
#include <echos/pci.h>
#include <echos/vmm.h>
#include <echos/types.h>
#include <echos/kprintf.h>

#define AHCI_CAP       0x00
#define AHCI_GHC       0x04
#define AHCI_IS        0x08
#define AHCI_PI        0x0C
#define AHCI_VS        0x10

#define AHCI_PORT_BASE 0x100
#define AHCI_PORT_STRIDE 0x80

#define PORT_CLB  0x00
#define PORT_CLBU 0x04
#define PORT_FB   0x08
#define PORT_FBU  0x0C
#define PORT_IS   0x10
#define PORT_CMD  0x18
#define PORT_TFD  0x20
#define PORT_SIG  0x24
#define PORT_SSTS 0x28
#define PORT_SERR 0x30
#define PORT_CI   0x38

#define GHC_AE  (1u << 31)
#define CMD_ST  (1u << 0)
#define CMD_FRE (1u << 4)
#define CMD_CR  (1u << 15)
#define CMD_FR  (1u << 14)

#define TFD_ERR (1u << 0)
#define TFD_DF  (1u << 5)
#define IS_TFES (1u << 30)

#define SATA_SIG_ATA   0x00000101u
#define SATA_SIG_ATAPI 0xEB140101u

#define AHCI_MAX_DISKS 4
#define AHCI_TIMEOUT   5000000u

struct ahci_command_header {
    uint32_t flags; /* CFL bits 0-4, W bit 6, PRDTL bits 16-31 */
    uint32_t transferred;
    uint32_t table_low;
    uint32_t table_high;
    uint32_t reserved[4];
} __attribute__((packed));

struct ahci_prdt_entry {
    uint32_t address_low;
    uint32_t address_high;
    uint32_t reserved;
    uint32_t byte_count; /* length - 1, bit 31 = interrupt */
} __attribute__((packed));

struct ahci_command_table {
    uint8_t command_fis[64];
    uint8_t atapi_command[16];
    uint8_t reserved[48];
    struct ahci_prdt_entry entries[1];
} __attribute__((packed));

struct ahci_disk {
    struct block_device device;
    uint32_t port;
    uint64_t sector_count;
    bool lba48;
    char model[41];
};

static volatile uint32_t *hba;
static struct ahci_disk disks[AHCI_MAX_DISKS];
static uint64_t disk_count;
static uint32_t port_count;

/*
 * DMA structures. 4 KiB alignment keeps each of them inside a single page
 * and satisfies the 1 KiB / 256 B / 128 B alignment rules at once.
 */
static struct ahci_command_header command_list[32] __attribute__((aligned(4096)));
static uint8_t fis_receive[256] __attribute__((aligned(4096)));
static struct ahci_command_table command_table __attribute__((aligned(4096)));
static uint8_t data_buffer[512] __attribute__((aligned(4096)));

static uint32_t hba_read(uint32_t offset) {
    return hba[offset / 4];
}

static void hba_write(uint32_t offset, uint32_t value) {
    hba[offset / 4] = value;
    __asm__ volatile("" : : : "memory");
}

static uint32_t port_read(uint32_t port, uint32_t offset) {
    return hba_read(AHCI_PORT_BASE + port * AHCI_PORT_STRIDE + offset);
}

static void port_write(uint32_t port, uint32_t offset, uint32_t value) {
    hba_write(AHCI_PORT_BASE + port * AHCI_PORT_STRIDE + offset, value);
}

static bool wait_port_bit(uint32_t port, uint32_t offset, uint32_t bit,
                          bool set) {
    for (uint32_t i = 0; i < AHCI_TIMEOUT; i++) {
        bool value = (port_read(port, offset) & bit) != 0;
        if (value == set) {
            return true;
        }
    }
    return false;
}

static bool port_start(uint32_t port) {
    uint32_t command = port_read(port, PORT_CMD);
    command &= ~(CMD_ST | CMD_FRE);
    port_write(port, PORT_CMD, command);
    if (!wait_port_bit(port, PORT_CMD, CMD_CR, false) ||
        !wait_port_bit(port, PORT_CMD, CMD_FR, false)) {
        return false;
    }

    uint64_t list = vmm_virt_to_phys((uint64_t)command_list);
    uint64_t fis = vmm_virt_to_phys((uint64_t)fis_receive);
    if (list == 0 || fis == 0) {
        return false;
    }
    port_write(port, PORT_CLB, (uint32_t)list);
    port_write(port, PORT_CLBU, (uint32_t)(list >> 32));
    port_write(port, PORT_FB, (uint32_t)fis);
    port_write(port, PORT_FBU, (uint32_t)(fis >> 32));

    command = port_read(port, PORT_CMD);
    port_write(port, PORT_CMD, command | CMD_FRE);
    if (!wait_port_bit(port, PORT_CMD, CMD_FR, true)) {
        return false;
    }
    command = port_read(port, PORT_CMD);
    port_write(port, PORT_CMD, command | CMD_ST);
    if (!wait_port_bit(port, PORT_CMD, CMD_CR, true)) {
        return false;
    }

    port_write(port, PORT_IS, 0xFFFFFFFF);
    port_write(port, PORT_SERR, 0xFFFFFFFF);
    return true;
}

/*
 * `bytes` is the transfer length, or 0 for a command that carries no data (a
 * cache flush). A command without data has no PRDT entry, so the device never
 * touches memory for it.
 */
static bool issue_command(uint32_t port, uint8_t command, bool lba48,
                          uint64_t lba, uint16_t count, bool write,
                          void *buffer, uint32_t bytes) {
    if (bytes > 512) {
        return false;
    }
    if (bytes != 0 && buffer == NULL) {
        return false;
    }
    uint64_t table = vmm_virt_to_phys((uint64_t)&command_table);
    if (table == 0) {
        return false;
    }

    for (uint32_t i = 0; i < sizeof(command_list) / 4; i++) {
        ((volatile uint32_t *)command_list)[i] = 0;
    }
    for (uint32_t i = 0; i < sizeof(command_table) / 4; i++) {
        ((volatile uint32_t *)&command_table)[i] = 0;
    }

    struct ahci_command_header *header = &command_list[0];
    header->flags = 5u | (write ? (1u << 6) : 0) |
                    (bytes != 0 ? (1u << 16) : 0);
    header->table_low = (uint32_t)table;
    header->table_high = (uint32_t)(table >> 32);

    uint8_t *fis = command_table.command_fis;
    fis[0] = 0x27; /* host-to-device register FIS */
    fis[1] = 0x80; /* clear the busy bit */
    fis[2] = command;
    if (lba48) {
        fis[4] = (uint8_t)(lba & 0xFF);
        fis[5] = (uint8_t)((lba >> 8) & 0xFF);
        fis[6] = (uint8_t)((lba >> 16) & 0xFF);
        fis[7] = 0x40; /* LBA mode */
        fis[8] = (uint8_t)((lba >> 24) & 0xFF);
        fis[9] = (uint8_t)((lba >> 32) & 0xFF);
        fis[10] = (uint8_t)((lba >> 40) & 0xFF);
        fis[12] = (uint8_t)(count & 0xFF);
        fis[13] = (uint8_t)((count >> 8) & 0xFF);
    } else {
        /* LBA28: 24 address bits in the sector registers, bits 24-27 in the
         * device register, and an 8-bit sector count (256 encoded as 0). */
        if (lba >= 0x10000000ull || count > 256) {
            return false;
        }
        fis[4] = (uint8_t)(lba & 0xFF);
        fis[5] = (uint8_t)((lba >> 8) & 0xFF);
        fis[6] = (uint8_t)((lba >> 16) & 0xFF);
        fis[7] = (uint8_t)(0xE0 | ((lba >> 24) & 0x0F));
        fis[12] = (uint8_t)(count & 0xFF);
        fis[13] = 0;
    }

    if (bytes != 0) {
        uint64_t data = vmm_virt_to_phys((uint64_t)buffer);
        if (data == 0) {
            return false;
        }
        command_table.entries[0].address_low = (uint32_t)data;
        command_table.entries[0].address_high = (uint32_t)(data >> 32);
        command_table.entries[0].byte_count = (bytes - 1) & 0x3FFFFF;
    }

    port_write(port, PORT_IS, 0xFFFFFFFF);
    port_write(port, PORT_CI, 1);

    bool complete = false;
    for (uint32_t i = 0; i < AHCI_TIMEOUT; i++) {
        if ((port_read(port, PORT_CI) & 1) == 0) {
            complete = true;
            break;
        }
    }
    if (!complete) {
        return false;
    }
    if ((port_read(port, PORT_TFD) & (TFD_ERR | TFD_DF)) != 0 ||
        (port_read(port, PORT_IS) & IS_TFES) != 0) {
        return false;
    }
    return true;
}

static bool identify_disk(uint32_t port, struct ahci_disk *disk) {
    /* IDENTIFY carries no address, so the LBA mode is irrelevant here. */
    if (!issue_command(port, 0xEC, true, 0, 0, false, data_buffer, 512)) {
        return false;
    }

    uint16_t *words = (uint16_t *)data_buffer;
    uint32_t length = 0;
    /* ATA strings store the first character in the high byte of each word
     * and pad with spaces; interior spaces are part of the model name. */
    for (uint32_t i = 27; i <= 46 && length < 40; i++) {
        char high = (char)(words[i] >> 8);
        char low = (char)(words[i] & 0xFF);
        if (high == '\0') {
            break;
        }
        disk->model[length++] = high;
        if (low == '\0' || length >= 40) {
            break;
        }
        disk->model[length++] = low;
    }
    while (length > 0 && disk->model[length - 1] == ' ') {
        length--;
    }
    disk->model[length] = '\0';

    uint64_t sectors = (uint64_t)words[100] | ((uint64_t)words[101] << 16) |
                       ((uint64_t)words[102] << 32) |
                       ((uint64_t)words[103] << 48);
    disk->lba48 = sectors != 0;
    if (sectors == 0) {
        sectors = (uint64_t)words[60] | ((uint64_t)words[61] << 16);
    }
    if (sectors == 0) {
        return false;
    }
    disk->sector_count = sectors;
    return true;
}

static bool ahci_read(struct block_device *device, uint64_t lba,
                      uint32_t count, void *buffer) {
    struct ahci_disk *disk = device->driver_data;
    uint8_t *output = buffer;

    if (buffer == NULL && count != 0) {
        return false;
    }
    if (lba >= disk->sector_count || count > disk->sector_count - lba) {
        return false;
    }
    if (!disk->lba48 &&
        (lba >= 0x10000000ull || count > 0x10000000ull - lba)) {
        return false; /* the device only addresses 28 bits */
    }
    uint8_t cmd = disk->lba48 ? 0x25 : 0xC8; /* READ DMA EXT / READ DMA */
    for (uint32_t sector = 0; sector < count; sector++) {
        if (!issue_command(disk->port, cmd, disk->lba48, lba + sector, 1,
                           false, data_buffer, 512)) {
            return false;
        }
        for (uint32_t i = 0; i < 512; i++) {
            output[sector * 512 + i] = data_buffer[i];
        }
    }
    return true;
}

/*
 * One sector per WRITE DMA EXT command, copied through the controller's DMA
 * buffer first: the caller's buffer may be anywhere in the kernel's direct
 * map, while the controller needs a physically addressed single sector. A
 * failed command reports false immediately, so a write is all-or-nothing per
 * sector and the caller sees the first sector that did not reach the device.
 */
static bool ahci_write(struct block_device *device, uint64_t lba,
                       uint32_t count, const void *buffer) {
    struct ahci_disk *disk = device->driver_data;
    const uint8_t *input = buffer;

    if (buffer == NULL && count != 0) {
        return false;
    }
    if (lba >= disk->sector_count || count > disk->sector_count - lba) {
        return false;
    }
    if (!disk->lba48 &&
        (lba >= 0x10000000ull || count > 0x10000000ull - lba)) {
        return false; /* the device only addresses 28 bits */
    }
    uint8_t cmd = disk->lba48 ? 0x35 : 0xCA; /* WRITE DMA EXT / WRITE DMA */
    for (uint32_t sector = 0; sector < count; sector++) {
        for (uint32_t i = 0; i < 512; i++) {
            data_buffer[i] = input[sector * 512 + i];
        }
        if (!issue_command(disk->port, cmd, disk->lba48, lba + sector, 1, true,
                           data_buffer, 512)) {
            return false;
        }
    }
    return true;
}

/* FLUSH CACHE EXT: the device reports when its own write cache is on medium. */
static bool ahci_flush(struct block_device *device) {
    struct ahci_disk *disk = device->driver_data;
    return issue_command(disk->port, 0xE7, disk->lba48, 0, 0, false, NULL, 0);
}

bool ahci_init(void) {
    disk_count = 0;
    port_count = 0;

    const struct pci_device *controller = pci_find_class(0x01, 0x06);
    if (controller == NULL) {
        kprintf("AHCI        : no AHCI controller on the PCI bus\n");
        return false;
    }

    struct pci_address address = {
        .bus = controller->bus,
        .slot = controller->slot,
        .function = controller->function,
    };

    /* Memory space + bus mastering, then the ABAR in BAR5. */
    uint32_t command = pci_config_read32(address, 0x04);
    /* Only the low 16 bits are the command register; the upper half is
     * read-only status and must not be written back. */
    pci_config_write32(address, 0x04, (command & 0xFFFFu) | 0x0006u);

    uint32_t bar = pci_config_read32(address, 0x24) & ~0x0Fu;
    uint64_t abar = bar;
    if ((bar & 0x6) == 0x4) { /* 64-bit memory BAR */
        abar |= (uint64_t)pci_config_read32(address, 0x28) << 32;
    }
    if (abar == 0) {
        kprintf("AHCI        : BAR5 is not mapped\n");
        return false;
    }

    uint64_t registers = vmm_map_mmio(abar, 0x2000);
    if (registers == 0) {
        kprintf("AHCI        : could not map the HBA registers\n");
        return false;
    }
    hba = (volatile uint32_t *)registers;

    uint32_t capabilities = hba_read(AHCI_CAP);
    uint32_t version = hba_read(AHCI_VS);
    uint32_t implemented = hba_read(AHCI_PI);
    hba_write(AHCI_GHC, hba_read(AHCI_GHC) | GHC_AE);

    port_count = (capabilities & 0x1F) + 1;
    uint64_t detected = 0;

    for (uint32_t port = 0; port < port_count && port < 32; port++) {
        if ((implemented & (1u << port)) == 0) {
            continue;
        }
        if ((port_read(port, PORT_SSTS) & 0x0F) != 0x03) {
            continue; /* no device / not established */
        }

        uint32_t signature = port_read(port, PORT_SIG);
        if (signature == SATA_SIG_ATAPI) {
            continue; /* ATAPI: this driver is ATA-only */
        }
        if (signature != SATA_SIG_ATA) {
            continue;
        }
        detected++;

        if (disk_count >= AHCI_MAX_DISKS) {
            continue;
        }

        if (!port_start(port)) {
            kprintf("AHCI        : port %u did not start\n", port);
            continue;
        }

        struct ahci_disk *disk = &disks[disk_count];
        disk->port = port;
        if (!identify_disk(port, disk)) {
            kprintf("AHCI        : port %u identify failed\n", port);
            continue;
        }

        disk->device.name = disk_count == 0 ? "sda" : "sdb";
        disk->device.sector_count = disk->sector_count;
        disk->device.sector_size = 512;
        disk->device.read = ahci_read;
        disk->device.write = ahci_write;
        disk->device.flush = ahci_flush;
        disk->device.driver_data = disk;

        if (!block_register(&disk->device)) {
            kprintf("AHCI        : block registry is full\n");
            continue;
        }

        kprintf("Disk        : %s, %llu sectors (%llu MiB)%s, writable\n",
                disk->model[0] != '\0' ? disk->model : "SATA disk",
                disk->sector_count,
                (disk->sector_count * 512) / (1024 * 1024),
                disk->lba48 ? ", LBA48" : "");
        disk_count++;
    }

    kprintf("AHCI        : HBA rev %u.%u at %p, %u ports, %llu SATA disk(s)\n",
            (version >> 16) & 0xFFFF, version & 0xFF, (void *)abar,
            port_count, detected);
    return disk_count != 0;
}

uint64_t ahci_disk_count(void) {
    return disk_count;
}
