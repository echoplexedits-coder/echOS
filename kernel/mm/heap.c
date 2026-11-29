/*
 * EchOS — kernel heap.
 *
 * A single address-ordered, doubly-linked list of boundary-tagged blocks in
 * a dedicated virtual range. Every block carries its own size, so freeing
 * needs no size argument, and neighbouring free blocks are merged
 * immediately: the allocator degrades into fragmentation only when it has to.
 *
 * Backing memory comes from the physical frame allocator, one 4 KiB frame
 * per page, mapped on demand. Chunks are contiguous in virtual memory, which
 * keeps "coalesce with the previous block" a constant-time operation across
 * chunk boundaries.
 */

#include <echos/heap.h>
#include <echos/pmm.h>
#include <echos/vmm.h>
#include <echos/irq.h>
#include <echos/types.h>
#include <echos/kprintf.h>
#include <echos/panic.h>

#define BLOCK_MAGIC 0x4543484f53424c4bULL /* "ECHOSBLK" */
#define BLOCK_FREE  (1ULL << 0)

struct block {
    uint64_t size;      /* total block size, header included */
    uint64_t flags;     /* BLOCK_FREE when unallocated */
    uint64_t magic;     /* BLOCK_MAGIC while the header is valid */
    struct block *prev;
    struct block *next;
    uint64_t reserved;  /* keeps the header 48 bytes: payload stays 16-aligned */
};

#define BLOCK_HEADER sizeof(struct block)
#define BLOCK_MINIMUM (BLOCK_HEADER + HEAP_ALIGNMENT)

static struct block *heap_first;
static uint64_t heap_next = HEAP_BASE;
static uint64_t heap_mapped;
static uint64_t heap_chunks;

/*
 * Live accounting for diagnostics. These are updated in the allocator itself
 * rather than recomputed by walking the list, so the figures stay accurate for
 * every allocation path (kcalloc, krealloc and the in-kernel users).
 */
static uint64_t heap_live;
static uint64_t heap_peak;
static uint64_t heap_allocations;
static uint64_t heap_releases;
static uint64_t heap_failures;

static uint64_t align_up(uint64_t value, uint64_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

static void merge_with_next(struct block *block) {
    struct block *next = block->next;
    if (next == NULL || (next->flags & BLOCK_FREE) == 0) {
        return;
    }
    block->size += next->size;
    block->next = next->next;
    if (block->next != NULL) {
        block->next->prev = block;
    }
    next->magic = 0;
}

/*
 * Map `bytes` (rounded to whole chunks) after the current heap end and adopt
 * it as one free block. A partially mapped chunk is unwound completely: the
 * heap must never contain a hole the block list does not know about.
 */
static bool heap_extend(uint64_t bytes) {
    bytes = align_up(bytes, HEAP_CHUNK);
    if (bytes == 0 || bytes > HEAP_LIMIT - heap_next) {
        return false;
    }

    uint64_t start = heap_next;
    uint64_t mapped = 0;

    while (mapped < bytes) {
        uint64_t frame = pmm_alloc_frame();
        if (frame == 0) {
            break;
        }
        if (!vmm_map_page(start + mapped, frame,
                          VMM_WRITABLE | VMM_NO_EXECUTE)) {
            pmm_free_frame(frame);
            break;
        }
        mapped += VMM_PAGE_SIZE;
    }

    if (mapped != bytes) {
        for (uint64_t address = start; address < start + mapped;
             address += VMM_PAGE_SIZE) {
            uint64_t physical = vmm_virt_to_phys(address);
            vmm_unmap_page(address);
            if (physical != 0) {
                pmm_free_frame(physical);
            }
        }
        return false;
    }

    struct block *block = (struct block *)start;
    block->size = bytes;
    block->flags = BLOCK_FREE;
    block->magic = BLOCK_MAGIC;
    block->prev = NULL;
    block->next = NULL;

    struct block *last = heap_first;
    while (last != NULL && last->next != NULL) {
        last = last->next;
    }
    if (last == NULL) {
        heap_first = block;
    } else {
        last->next = block;
        block->prev = last;
        merge_with_next(last);
    }

    heap_next = start + mapped;
    heap_mapped += mapped;
    heap_chunks++;
    return true;
}

static struct block *find_block(uint64_t needed) {
    for (struct block *block = heap_first; block != NULL; block = block->next) {
        if ((block->flags & BLOCK_FREE) != 0 && block->size >= needed) {
            return block;
        }
    }
    return NULL;
}

bool heap_init(void) {
    heap_first = NULL;
    heap_next = HEAP_BASE;
    heap_mapped = 0;
    heap_chunks = 0;

    if (!heap_extend(HEAP_CHUNK)) {
        return false;
    }

    kprintf("Heap        : %llu KiB mapped at %p, %llu KiB chunks on demand\n",
            heap_mapped / 1024, (void *)HEAP_BASE, HEAP_CHUNK / 1024);
    return true;
}

static void *kmalloc_unlocked(size_t size) {
    /*
     * Reject sizes whose alignment arithmetic could wrap. Without this,
     * kmalloc(SIZE_MAX) would round down to a small block and hand back a
     * pointer far smaller than the caller asked for.
     */
    if (size == 0 || size > HEAP_SIZE - BLOCK_HEADER) {
        return NULL;
    }

    uint64_t needed = align_up(size, HEAP_ALIGNMENT) + BLOCK_HEADER;
    if (needed < BLOCK_MINIMUM) {
        needed = BLOCK_MINIMUM;
    }

    struct block *block = find_block(needed);
    if (block == NULL) {
        uint64_t request = needed > HEAP_CHUNK ? needed : HEAP_CHUNK;
        if (!heap_extend(request)) {
            return NULL;
        }
        block = find_block(needed);
        if (block == NULL) {
            return NULL;
        }
    }

    /* Split the tail off when what is left could hold another allocation. */
    if (block->size - needed >= BLOCK_MINIMUM) {
        struct block *rest = (struct block *)((uint8_t *)block + needed);
        rest->size = block->size - needed;
        rest->flags = BLOCK_FREE;
        rest->magic = BLOCK_MAGIC;
        rest->prev = block;
        rest->next = block->next;
        if (rest->next != NULL) {
            rest->next->prev = rest;
        }
        block->next = rest;
        block->size = needed;
    }

    block->flags = 0;
    heap_live += block->size - BLOCK_HEADER;
    if (heap_live > heap_peak) {
        heap_peak = heap_live;
    }
    heap_allocations++;
    return (void *)(block + 1);
}

/*
 * The heap list is shared by every thread now that the timer can preempt one
 * thread in the middle of an allocation. Interrupts are the only source of
 * asynchrony, so disabling them around a single list update is a complete
 * lock on this single-CPU kernel.
 */
void *kmalloc(size_t size) {
    uint64_t flags = irq_save_disable();
    void *memory = kmalloc_unlocked(size);
    if (memory == NULL) {
        heap_failures++;
    }
    irq_restore(flags);
    return memory;
}

void *kcalloc(size_t count, size_t size) {
    if (count == 0 || size == 0) {
        return NULL;
    }
    if (count > (~(size_t)0) / size) {
        return NULL; /* multiplication would wrap */
    }
    size_t total = count * size;
    uint8_t *memory = kmalloc(total);
    if (memory == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < total; i++) {
        memory[i] = 0;
    }
    return memory;
}

static void kfree_unlocked(void *pointer) {
    if (pointer == NULL) {
        return;
    }

    struct block *block = (struct block *)pointer - 1;
    if ((uint64_t)block < HEAP_BASE || (uint64_t)block >= heap_next ||
        block->magic != BLOCK_MAGIC || (block->flags & BLOCK_FREE) != 0) {
        panic("kfree: pointer was not allocated by kmalloc");
    }
    heap_live -= block->size - BLOCK_HEADER;
    heap_releases++;

    block->flags |= BLOCK_FREE;

    merge_with_next(block);
    if (block->prev != NULL && (block->prev->flags & BLOCK_FREE) != 0) {
        merge_with_next(block->prev);
    }
}

void kfree(void *pointer) {
    uint64_t flags = irq_save_disable();
    kfree_unlocked(pointer);
    irq_restore(flags);
}

static void *krealloc_unlocked(void *pointer, size_t size) {
    if (pointer == NULL) {
        return kmalloc_unlocked(size);
    }
    if (size == 0) {
        kfree_unlocked(pointer);
        return NULL;
    }

    struct block *block = (struct block *)pointer - 1;
    if ((uint64_t)block < HEAP_BASE || (uint64_t)block >= heap_next ||
        block->magic != BLOCK_MAGIC || (block->flags & BLOCK_FREE) != 0) {
        panic("krealloc: pointer was not allocated by kmalloc");
    }

    if (size > HEAP_SIZE - BLOCK_HEADER) {
        return NULL;
    }
    uint64_t needed = align_up(size, HEAP_ALIGNMENT) + BLOCK_HEADER;
    if (needed < BLOCK_MINIMUM) {
        needed = BLOCK_MINIMUM;
    }

    if (block->size >= needed) {
        if (block->size - needed >= BLOCK_MINIMUM) {
            uint64_t before = block->size - BLOCK_HEADER;
            struct block *rest = (struct block *)((uint8_t *)block + needed);
            rest->size = block->size - needed;
            rest->flags = BLOCK_FREE;
            rest->magic = BLOCK_MAGIC;
            rest->prev = block;
            rest->next = block->next;
            if (rest->next != NULL) {
                rest->next->prev = rest;
            }
            block->next = rest;
            block->size = needed;
            merge_with_next(rest);
            heap_live -= before - (block->size - BLOCK_HEADER);
        }
        return pointer;
    }

    uint8_t *replacement = kmalloc_unlocked(size);
    if (replacement == NULL) {
        return NULL;
    }
    uint8_t *source = pointer;
    uint64_t old_payload = block->size - BLOCK_HEADER;
    uint64_t copy = old_payload < size ? old_payload : size;
    for (uint64_t i = 0; i < copy; i++) {
        replacement[i] = source[i];
    }
    kfree_unlocked(pointer);
    return replacement;
}

void *krealloc(void *pointer, size_t size) {
    uint64_t flags = irq_save_disable();
    void *memory = krealloc_unlocked(pointer, size);
    irq_restore(flags);
    return memory;
}

uint64_t heap_mapped_bytes(void) {
    return heap_mapped;
}

uint64_t heap_free_bytes(void) {
    uint64_t total = 0;
    for (struct block *block = heap_first; block != NULL; block = block->next) {
        if ((block->flags & BLOCK_FREE) != 0) {
            total += block->size - BLOCK_HEADER;
        }
    }
    return total;
}

uint64_t heap_used_bytes(void) {
    uint64_t total = 0;
    for (struct block *block = heap_first; block != NULL; block = block->next) {
        if ((block->flags & BLOCK_FREE) == 0) {
            total += block->size - BLOCK_HEADER;
        }
    }
    return total;
}

uint64_t heap_alloc_count(void) {
    uint64_t total = 0;
    for (struct block *block = heap_first; block != NULL; block = block->next) {
        if ((block->flags & BLOCK_FREE) == 0) {
            total++;
        }
    }
    return total;
}

uint64_t heap_chunk_count(void) {
    return heap_chunks;
}

uint64_t heap_live_bytes(void) {
    return heap_live;
}

uint64_t heap_peak_bytes(void) {
    return heap_peak;
}

uint64_t heap_allocation_total(void) {
    return heap_allocations;
}

uint64_t heap_release_total(void) {
    return heap_releases;
}

uint64_t heap_failure_total(void) {
    return heap_failures;
}

uint64_t heap_largest_free_bytes(void) {
    uint64_t largest = 0;
    for (struct block *block = heap_first; block != NULL; block = block->next) {
        if ((block->flags & BLOCK_FREE) != 0) {
            uint64_t bytes = block->size - BLOCK_HEADER;
            if (bytes > largest) {
                largest = bytes;
            }
        }
    }
    return largest;
}
