/*
 * EchOS — Limine requests and boot-structure reservation.
 *
 * Limine answers a request by pointing `response` at a structure that lives
 * in bootloader-owned memory (reachable through the HHDM). The kernel keeps
 * reading those structures long after boot: the memory map, the bootloader
 * name, the command line and the framebuffer description are used by the
 * boot report and by later subsystems.
 *
 * This file owns the single request table and reserves every structure the
 * kernel dereferences, in physical frames, so the allocator cannot hand that
 * memory out later. The pointers are HHDM virtual addresses, so they are
 * translated back before reservation — reserving the virtual pointer would
 * clamp to nothing (the earlier Milestone 4 code did exactly that).
 */

#include <limine.h>

#include <echos/bootinfo.h>
#include <echos/block.h>

__attribute__((used, section(".limine_requests")))
static volatile struct limine_module_request modules = {
    .id = LIMINE_MODULE_REQUEST_ID,
};

/* The checked block wrappers validate the sector range before dispatch. */
static bool live_read(struct block_device *disk, uint64_t lba, uint32_t count,
                      void *buffer) {
    const uint8_t *src = (uint8_t *)disk->driver_data + lba * BLOCK_SECTOR_SIZE;
    for (uint64_t i = 0; i < (uint64_t)count * BLOCK_SECTOR_SIZE; i++)
        ((uint8_t *)buffer)[i] = src[i];
    return true;
}

static bool live_write(struct block_device *disk, uint64_t lba, uint32_t count,
                       const void *buffer) {
    uint8_t *dst = (uint8_t *)disk->driver_data + lba * BLOCK_SECTOR_SIZE;
    for (uint64_t i = 0; i < (uint64_t)count * BLOCK_SECTOR_SIZE; i++)
        dst[i] = ((const uint8_t *)buffer)[i];
    return true;
}

static struct block_device live_disk = {
    .name = "ram0", .sector_size = BLOCK_SECTOR_SIZE,
    .read = live_read, .write = live_write,
};

bool bootinfo_register_live_disk(void) {
    return live_disk.driver_data && block_register(&live_disk);
}
#include <echos/pmm.h>
#include <echos/types.h>

__attribute__((used, section(".limine_requests")))
volatile struct limine_bootloader_info_request bootloader_info_request = {
    .id = LIMINE_BOOTLOADER_INFO_REQUEST_ID,
    .revision = 0,
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_firmware_type_request firmware_type_request = {
    .id = LIMINE_FIRMWARE_TYPE_REQUEST_ID,
    .revision = 0,
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_memmap_request memmap_request = {
    .id = LIMINE_MEMMAP_REQUEST_ID,
    .revision = 0,
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_hhdm_request hhdm_request = {
    .id = LIMINE_HHDM_REQUEST_ID,
    .revision = 0,
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST_ID,
    .revision = 0,
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_executable_cmdline_request cmdline_request = {
    .id = LIMINE_EXECUTABLE_CMDLINE_REQUEST_ID,
    .revision = 0,
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_executable_address_request exec_address_request = {
    .id = LIMINE_EXECUTABLE_ADDRESS_REQUEST_ID,
    .revision = 0,
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_rsdp_request rsdp_request = {
    .id = LIMINE_RSDP_REQUEST_ID,
    .revision = 0,
};

static struct bootinfo_stats stats;

static uint64_t string_length(const char *text) {
    uint64_t length = 0;
    if (text == NULL) {
        return 0;
    }
    while (text[length] != '\0') {
        length++;
    }
    return length + 1; /* include the terminator: the kernel reads it too */
}

static uint64_t boot_physical(uint64_t virtual, uint64_t hhdm_offset) {
    /* Limine protocol responses always live in the HHDM on x86_64. */
    if (hhdm_offset != 0 && virtual >= hhdm_offset) {
        return virtual - hhdm_offset;
    }
    return virtual;
}

static void reserve(void *pointer, uint64_t length, uint64_t hhdm_offset) {
    if (pointer == NULL || length == 0) {
        return;
    }
    pmm_reserve(boot_physical((uint64_t)pointer, hhdm_offset), length);
    stats.structures++;
    stats.bytes += length;
}

struct bootinfo_stats bootinfo_reserve(uint64_t hhdm_offset) {
    stats.structures = 0;
    stats.bytes = 0;

    /* Snapshot the module before bootloader metadata can be reclaimed. */
    if (modules.response && modules.response->module_count == 1) {
        struct limine_file *image = modules.response->modules[0];
        if (image->address && image->size && image->size % BLOCK_SECTOR_SIZE == 0) {
            reserve(image->address, image->size, hhdm_offset);
            live_disk.driver_data = image->address;
            live_disk.sector_count = image->size / BLOCK_SECTOR_SIZE;
        }
    }

    if (bootloader_info_request.response != NULL) {
        const struct limine_bootloader_info_response *info =
            bootloader_info_request.response;
        reserve((void *)info, sizeof(*info), hhdm_offset);
        reserve(info->name, string_length(info->name), hhdm_offset);
        reserve(info->version, string_length(info->version), hhdm_offset);
    }

    reserve((void *)firmware_type_request.response,
            sizeof(struct limine_firmware_type_response), hhdm_offset);
    reserve((void *)hhdm_request.response,
            sizeof(struct limine_hhdm_response), hhdm_offset);
    reserve((void *)exec_address_request.response,
            sizeof(struct limine_executable_address_response), hhdm_offset);

    if (cmdline_request.response != NULL) {
        const struct limine_executable_cmdline_response *cmdline =
            cmdline_request.response;
        reserve((void *)cmdline, sizeof(*cmdline), hhdm_offset);
        reserve(cmdline->cmdline, string_length(cmdline->cmdline), hhdm_offset);
    }

    if (memmap_request.response != NULL) {
        const struct limine_memmap_response *memmap = memmap_request.response;
        reserve((void *)memmap, sizeof(*memmap), hhdm_offset);
        reserve((void *)memmap->entries,
                memmap->entry_count * sizeof(struct limine_memmap_entry *),
                hhdm_offset);
        for (uint64_t i = 0; i < memmap->entry_count; i++) {
            reserve((void *)memmap->entries[i],
                    sizeof(struct limine_memmap_entry), hhdm_offset);
        }
    }

    if (framebuffer_request.response != NULL) {
        const struct limine_framebuffer_response *fb = framebuffer_request.response;
        reserve((void *)fb, sizeof(*fb), hhdm_offset);
        reserve((void *)fb->framebuffers,
                fb->framebuffer_count * sizeof(struct limine_framebuffer *),
                hhdm_offset);
        for (uint64_t i = 0; i < fb->framebuffer_count; i++) {
            reserve((void *)fb->framebuffers[i], sizeof(struct limine_framebuffer),
                    hhdm_offset);
        }
    }

    reserve((void *)rsdp_request.response,
            sizeof(struct limine_rsdp_response), hhdm_offset);

    return stats;
}
