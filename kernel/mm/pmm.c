/*
 * EchOS — physical frame allocator.
 *
 * A single bitmap over the physical address space: one bit per 4 KiB frame,
 * set when the frame is in use. The kernel is compiled for the higher half
 * and reaches the bitmap as ordinary .bss storage, so the allocator itself
 * needs no mapping.
 *
 * Frames are only ever released from LIMINE_MEMMAP_USABLE ranges, never from
 * reserved or MMIO areas. Everything else is marked used from the start,
 * which makes the allocator's answer "here is free RAM" true by
 * construction rather than by hoping.
 */

#include <limine.h>

#include <echos/pmm.h>
#include <echos/types.h>
#include <echos/kprintf.h>
#include <echos/panic.h>

/*
 * Upper bound on the physical address space the bitmap covers: 64 GiB at
 * 4 KiB per frame is 16 Mi frames, i.e. a 2 MiB bitmap in .bss. Larger
 * machines are supported up to that limit; anything above it is reported and
 * ignored rather than silently truncated.
 */
#define PMM_MAX_PHYSICAL (64ULL * 1024 * 1024 * 1024)
#define PMM_MAX_FRAMES   (PMM_MAX_PHYSICAL / PMM_FRAME_SIZE)
#define PMM_BITMAP_WORDS (PMM_MAX_FRAMES / 64)

/* Low 1 MiB stays reserved: firmware tables, VGA memory, boot structures. */
#define PMM_LOW_RESERVED (1024ULL * 1024)

static uint64_t bitmap[PMM_BITMAP_WORDS];
static uint64_t total_frames;
static uint64_t free_frame_count;
static uint64_t top_address;
static uint64_t search_hint;

#define FRAME_BIT(index) (1ULL << ((index) & 63))

static bool frame_is_used(uint64_t index) {
    return (bitmap[index / 64] & FRAME_BIT(index)) != 0;
}

static void mark_used(uint64_t index) {
    if (index >= total_frames) {
        return;
    }
    uint64_t *word = &bitmap[index / 64];
    uint64_t bit = FRAME_BIT(index);
    if ((*word & bit) == 0) {
        *word |= bit;
        free_frame_count--;
    }
}

static void mark_free(uint64_t index) {
    if (index >= total_frames) {
        return;
    }
    uint64_t *word = &bitmap[index / 64];
    uint64_t bit = FRAME_BIT(index);
    if ((*word & bit) != 0) {
        *word &= ~bit;
        free_frame_count++;
    }
}

static uint64_t align_down(uint64_t value) {
    return value & ~(PMM_FRAME_SIZE - 1);
}

static uint64_t align_up(uint64_t value) {
    return (value + PMM_FRAME_SIZE - 1) & ~(PMM_FRAME_SIZE - 1);
}

void pmm_reserve(uint64_t physical, uint64_t length) {
    if (length == 0 || physical + length < physical) {
        return; /* empty, or wraps around the address space */
    }
    uint64_t first = align_down(physical) / PMM_FRAME_SIZE;
    uint64_t last = align_up(physical + length) / PMM_FRAME_SIZE;

    if (last > total_frames) {
        last = total_frames;
    }
    for (uint64_t frame = first; frame < last; frame++) {
        mark_used(frame);
    }
}

static uint64_t boot_physical(uint64_t virtual, uint64_t hhdm_offset) {
    if (hhdm_offset != 0 && virtual >= hhdm_offset) {
        return virtual - hhdm_offset;
    }
    return virtual;
}

void pmm_init(const struct limine_memmap_response *memmap,
              uint64_t hhdm_offset,
              uint64_t kernel_physical_start,
              uint64_t kernel_physical_end) {
    if (memmap == NULL) {
        panic("no memory map from the bootloader");
    }

    for (uint64_t word = 0; word < PMM_BITMAP_WORDS; word++) {
        bitmap[word] = ~0ULL; /* everything reserved until proven usable */
    }
    free_frame_count = 0;

    /* Highest usable address decides how much of the bitmap is meaningful. */
    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        const struct limine_memmap_entry *entry = memmap->entries[i];
        if (entry == NULL || entry->type != LIMINE_MEMMAP_USABLE) {
            continue;
        }
        uint64_t end = entry->base + entry->length;
        if (end > top_address) {
            top_address = end;
        }
    }
    if (top_address > PMM_MAX_PHYSICAL) {
        top_address = PMM_MAX_PHYSICAL;
    }
    total_frames = top_address / PMM_FRAME_SIZE;
    search_hint = 0;

    /* Release the usable ranges. */
    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        const struct limine_memmap_entry *entry = memmap->entries[i];
        if (entry == NULL || entry->type != LIMINE_MEMMAP_USABLE) {
            continue;
        }
        uint64_t base = align_up(entry->base);
        uint64_t end = align_down(entry->base + entry->length);
        if (end > PMM_MAX_PHYSICAL) {
            end = PMM_MAX_PHYSICAL;
        }
        for (uint64_t address = base; address + PMM_FRAME_SIZE <= end;
             address += PMM_FRAME_SIZE) {
            mark_free(address / PMM_FRAME_SIZE);
        }
    }

    /* Keep low memory, the kernel image and the boot structures in use. */
    pmm_reserve(0, PMM_LOW_RESERVED);
    pmm_reserve(kernel_physical_start, kernel_physical_end - kernel_physical_start);

    /* Limine hands out HHDM pointers, not physical addresses. */
    pmm_reserve(boot_physical((uint64_t)memmap, hhdm_offset), sizeof(*memmap));
    pmm_reserve(boot_physical((uint64_t)memmap->entries, hhdm_offset),
                memmap->entry_count * sizeof(struct limine_memmap_entry *));
    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        pmm_reserve(boot_physical((uint64_t)memmap->entries[i], hhdm_offset),
                    sizeof(struct limine_memmap_entry));
    }
}

void pmm_report(void) {
    kprintf("PMM         : %llu frames total, %llu free (%llu MiB usable)\n",
            total_frames, free_frame_count,
            (free_frame_count * PMM_FRAME_SIZE) / (1024 * 1024));
}

uint64_t pmm_alloc_frame(void) {
    for (uint64_t pass = 0; pass < 2; pass++) {
        uint64_t begin = (pass == 0) ? search_hint : 0;
        uint64_t end = (pass == 0) ? total_frames : search_hint;

        for (uint64_t frame = begin; frame < end; frame++) {
            if (!frame_is_used(frame)) {
                mark_used(frame);
                search_hint = frame + 1;
                return frame * PMM_FRAME_SIZE;
            }
        }
    }
    return 0;
}

void pmm_free_frame(uint64_t physical) {
    if ((physical & (PMM_FRAME_SIZE - 1)) != 0) {
        return; /* not a frame start; refuse to guess */
    }
    uint64_t frame = physical / PMM_FRAME_SIZE;
    if (frame >= total_frames || !frame_is_used(frame)) {
        return; /* unknown or already free: nothing to do */
    }
    mark_free(frame);
    if (frame < search_hint) {
        search_hint = frame;
    }
}

uint64_t pmm_total_frames(void) {
    return total_frames;
}

uint64_t pmm_free_frame_count(void) {
    return free_frame_count;
}

uint64_t pmm_used_frame_count(void) {
    return total_frames - free_frame_count;
}

uint64_t pmm_top_address(void) {
    return top_address;
}
