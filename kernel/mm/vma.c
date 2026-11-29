/*
 * EchOS — virtual memory areas.
 *
 * A sorted, non-overlapping array of [start, end) ranges per address space.
 * See <echos/vma.h> for why the kernel needs this on top of the page tables.
 *
 * Every operation is page aligned before it touches the list: a caller asking
 * to remove part of a page is asking to remove the whole page, because that is
 * how page tables work and pretending otherwise would leave a program owning a
 * fragment of a page it thinks it released.
 */

#include <echos/vma.h>
#include <echos/vmm.h>
#include <echos/types.h>

#define PAGE VMM_PAGE_SIZE

static uint64_t round_up(uint64_t value) {
    return (value + PAGE - 1) & ~(PAGE - 1);
}

void vma_space_init(struct vma_space *space) {
    if (space == NULL) {
        return;
    }
    space->count = 0;
}

void vma_space_clear(struct vma_space *space) {
    vma_space_init(space);
}

struct vma_entry *vma_space_find(struct vma_space *space, uint64_t address) {
    if (space == NULL) {
        return NULL;
    }
    for (uint32_t i = 0; i < space->count; i++) {
        struct vma_entry *entry = &space->entries[i];
        if (address >= entry->start && address < entry->end) {
            return entry;
        }
    }
    return NULL;
}

const struct vma_entry *vma_space_find_const(const struct vma_space *space,
                                             uint64_t address) {
    return vma_space_find((struct vma_space *)space, address);
}

bool vma_space_add(struct vma_space *space, uint64_t start, uint64_t length,
                   uint64_t prot, uint32_t flags) {
    if (space == NULL || length == 0) {
        return false;
    }
    if ((start & (PAGE - 1)) != 0) {
        return false;
    }
    uint64_t end = start + length;
    if (end < start) {
        return false; /* wrapped */
    }
    end = round_up(end);
    if (end <= start || start < VMA_BASE || end > VMA_LIMIT) {
        return false;
    }
    if (space->count >= VMA_MAX) {
        return false;
    }

    uint32_t index = 0;
    while (index < space->count && space->entries[index].start < start) {
        index++;
    }

    /* Overlaps the successor? */
    if (index < space->count && space->entries[index].start < end) {
        return false;
    }
    /* Overlaps the predecessor? */
    if (index > 0 && space->entries[index - 1].end > start) {
        return false;
    }

    for (uint32_t i = space->count; i > index; i--) {
        space->entries[i] = space->entries[i - 1];
    }
    space->entries[index].start = start;
    space->entries[index].end = end;
    space->entries[index].prot = prot & (VMM_WRITABLE | VMM_NO_EXECUTE);
    space->entries[index].flags = flags;
    space->entries[index].pad = 0;
    space->count++;
    return true;
}

bool vma_space_remove(struct vma_space *space, uint64_t start, uint64_t length) {
    if (space == NULL || length == 0) {
        return false;
    }
    uint64_t end = round_up(start + length);
    start &= ~(PAGE - 1);
    if (end <= start) {
        return false;
    }

    /*
     * An area that contains the hole entirely becomes two areas, which needs
     * one free slot. Refuse before modifying anything if it is not there.
     */
    uint32_t splits = 0;
    for (uint32_t i = 0; i < space->count; i++) {
        const struct vma_entry *entry = &space->entries[i];
        if (entry->start < start && entry->end > end) {
            splits++;
        }
        if (entry->start >= end) {
            break;
        }
    }
    if (space->count + splits > VMA_MAX) {
        return false;
    }

    for (uint32_t i = 0; i < space->count;) {
        struct vma_entry *entry = &space->entries[i];

        if (entry->end <= start || entry->start >= end) {
            i++;
            continue;
        }

        if (entry->start < start && entry->end > end) {
            /* Split: keep the head, add the tail after it. */
            uint64_t tail_start = end;
            uint64_t tail_end = entry->end;
            uint64_t prot = entry->prot;
            uint32_t flags = entry->flags;

            entry->end = start;
            for (uint32_t j = space->count; j > i + 1; j--) {
                space->entries[j] = space->entries[j - 1];
            }
            space->entries[i + 1].start = tail_start;
            space->entries[i + 1].end = tail_end;
            space->entries[i + 1].prot = prot;
            space->entries[i + 1].flags = flags;
            space->entries[i + 1].pad = 0;
            space->count++;
            i += 2;
            continue;
        }

        if (entry->start < start) {
            entry->end = start; /* trim the tail */
            i++;
            continue;
        }
        if (entry->end > end) {
            entry->start = end; /* trim the head */
            i++;
            continue;
        }

        /* Fully covered: drop it. */
        for (uint32_t j = i; j + 1 < space->count; j++) {
            space->entries[j] = space->entries[j + 1];
        }
        space->count--;
    }
    return true;
}

uint64_t vma_space_find_gap(const struct vma_space *space, uint64_t hint,
                            uint64_t length) {
    if (space == NULL || length == 0) {
        return 0;
    }
    length = round_up(length);
    uint64_t candidate = round_up(hint);
    if (candidate < VMA_BASE) {
        candidate = VMA_BASE;
    }

    for (uint32_t i = 0; i < space->count; i++) {
        const struct vma_entry *entry = &space->entries[i];
        if (entry->end <= candidate) {
            continue;
        }
        if (entry->start >= candidate && entry->start - candidate >= length) {
            break; /* it fits before this area */
        }
        candidate = round_up(entry->end);
    }

    if (candidate < VMA_BASE || candidate + length < candidate ||
        candidate + length > VMA_LIMIT) {
        return 0;
    }
    return candidate;
}

struct vma_entry *vma_space_protect(struct vma_space *space, uint64_t start,
                                    uint64_t length, uint64_t prot) {
    if (space == NULL || length == 0) {
        return NULL;
    }
    uint64_t end = round_up(start + length);
    start &= ~(PAGE - 1);
    if (end <= start) {
        return NULL;
    }

    struct vma_entry *entry = vma_space_find(space, start);
    if (entry == NULL || entry->start > start || entry->end < end) {
        /* mprotect must be asked of an area that already owns every page. */
        return NULL;
    }
    entry->prot = prot & (VMM_WRITABLE | VMM_NO_EXECUTE);
    return entry;
}
