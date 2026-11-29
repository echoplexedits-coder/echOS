/* EchOS — physical frame allocator (4 KiB frames, reference counted) */
#ifndef ECHOS_PMM_H
#define ECHOS_PMM_H

#include <limine.h>
#include <echos/types.h>

#define PMM_FRAME_SIZE 4096ULL

/*
 * Every frame the allocator hands out carries a reference count.
 *
 * The bitmap answers "is this frame free?" and the count answers "how many
 * owners share it?". A plain allocation is count 1. Copy-on-write fork shares
 * a writable frame by retaining it (count 2 or more) and putting both
 * mappings in a copy-on-write state, and a page-table clone shares read-only
 * text the same way. Releasing a frame drops one reference and only returns
 * it to the bitmap when the last owner is gone -- which is what makes a
 * shared page impossible to free out from under a surviving address space.
 *
 * The count is one byte, so a frame can be shared by at most 255 address
 * spaces. Exceeding that is refused (the caller sees an allocation failure)
 * rather than wrapping to zero and freeing a live page.
 */
#define PMM_REF_MAX 255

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

/* Allocate one raw (uninitialised) 4 KiB frame; returns 0 when memory is spent.
 * The returned frame has reference count 1. */
uint64_t pmm_alloc_frame(void);

/* Drop one reference to a frame. The frame returns to the free bitmap when the
 * count reaches zero. Releasing a frame that is already free, or releasing
 * more references than were taken, is a kernel bug: it is counted and panics,
 * because continuing would hand the same memory to two owners. */
void pmm_free_frame(uint64_t physical);

/* Take an extra reference to a live frame; false when the frame is unknown,
 * free, or already at PMM_REF_MAX. */
bool pmm_frame_retain(uint64_t physical);

/* Current reference count of a frame (0 when it is free or unknown). */
uint32_t pmm_frame_refcount(uint64_t physical);

/* Mark [physical, physical + length) as in use (rounded out to frames). */
void pmm_reserve(uint64_t physical, uint64_t length);

uint64_t pmm_total_frames(void);
uint64_t pmm_free_frame_count(void);
uint64_t pmm_used_frame_count(void);

/* Highest usable physical address seen in the boot memory map. */
uint64_t pmm_top_address(void);

/* ---- diagnostics ------------------------------------------------------- */

/* Successful allocations and releases since boot. */
uint64_t pmm_alloc_count(void);
uint64_t pmm_release_count(void);

/* Frames that were released more times than they were retained. Zero on a
 * healthy boot; the boot test asserts it. */
uint64_t pmm_double_free_count(void);

/* Allocation requests that found no free frame. */
uint64_t pmm_out_of_memory_count(void);

/* Fraction of the managed frames that have ever been in use at once. */
uint64_t pmm_peak_used_frames(void);

/* Frames currently shared by more than one owner. */
uint64_t pmm_shared_frame_count(void);

/* Longest run of consecutive free frames, in frames. Walks the bitmap, so it
 * is a diagnostic and not something an allocation path may call. */
uint64_t pmm_largest_free_run(void);

/*
 * Verify the allocator's own bookkeeping: recount the bitmap and the
 * reference table and compare them with the running counters. Fills any
 * non-NULL out parameter with the audited values. Returns false when the
 * bitmap and counters disagree, or a frame is free with a non-zero reference
 * count -- either of which means the allocator is corrupt.
 */
bool pmm_audit(uint64_t *free_frames, uint64_t *used_frames,
               uint64_t *shared_frames);

#endif /* ECHOS_PMM_H */
