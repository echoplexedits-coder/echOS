/* EchOS — physical frame allocator (4 KiB frames from the Limine memory map) */
#ifndef ECHOS_PMM_H
#define ECHOS_PMM_H

#include <limine.h>
#include <echos/types.h>

#define PMM_FRAME_SIZE 4096ULL

/*
 * Build the frame bitmap from the boot memory map. Every frame starts out
 * reserved; only LIMINE_MEMMAP_USABLE ranges below the supported physical
 * limit are released. Low memory (below 1 MiB), the kernel image and the
 * memory-map structures themselves are reserved as well; the remaining
 * Limine structures are reserved by bootinfo_reserve() (see
 * echos/bootinfo.h), which must be called before the first allocation.
 *
 * `hhdm_offset` turns the HHDM virtual pointers Limine returns into the
 * physical addresses the bitmap tracks.
 */
void pmm_init(const struct limine_memmap_response *memmap,
              uint64_t hhdm_offset,
              uint64_t kernel_physical_start,
              uint64_t kernel_physical_end);

/* Print the frame totals (after pmm_init and bootinfo_reserve). */
void pmm_report(void);

/* Allocate one raw (uninitialised) 4 KiB frame; returns 0 when memory is spent. */
uint64_t pmm_alloc_frame(void);

/* Return a frame obtained from pmm_alloc_frame(). */
void pmm_free_frame(uint64_t physical);

/* Mark [physical, physical + length) as in use (rounded out to frames). */
void pmm_reserve(uint64_t physical, uint64_t length);

uint64_t pmm_total_frames(void);
uint64_t pmm_free_frame_count(void);
uint64_t pmm_used_frame_count(void);

/* Highest usable physical address seen in the boot memory map. */
uint64_t pmm_top_address(void);

#endif /* ECHOS_PMM_H */
