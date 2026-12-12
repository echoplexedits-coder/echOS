/* EchOS — Limine boot information requests and structure reservation */
#ifndef ECHOS_BOOTINFO_H
#define ECHOS_BOOTINFO_H

#include <limine.h>
#include <echos/types.h>

/*
 * The requests themselves live in kernel/boot/bootinfo.c (inside the
 * `.limine_requests` image section) so that the frame allocator can reserve
 * every response structure and string without a second copy of the request
 * table.
 */
extern volatile struct limine_bootloader_info_request bootloader_info_request;
extern volatile struct limine_firmware_type_request firmware_type_request;
extern volatile struct limine_memmap_request memmap_request;
extern volatile struct limine_hhdm_request hhdm_request;
extern volatile struct limine_framebuffer_request framebuffer_request;
extern volatile struct limine_executable_cmdline_request cmdline_request;
extern volatile struct limine_executable_address_request exec_address_request;
extern volatile struct limine_rsdp_request rsdp_request;

struct bootinfo_stats {
    uint64_t structures; /* number of Limine structures/strings reserved */
    uint64_t bytes;      /* their total size, rounded out to frames */
};

/*
 * Mark every Limine structure the kernel still reads as used in the frame
 * allocator: the responses, pointer arrays, memmap entries and the strings
 * (bootloader name/version, command line). Call once after pmm_init().
 *
 * `hhdm_offset` converts the HHDM virtual pointers Limine hands out into the
 * physical addresses the allocator reserves.
 */
struct bootinfo_stats bootinfo_reserve(uint64_t hhdm_offset);

bool bootinfo_register_live_disk(void);

#endif /* ECHOS_BOOTINFO_H */
