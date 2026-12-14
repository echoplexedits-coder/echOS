/* EchOS — virtual memory areas (Milestone 11) */
#ifndef ECHOS_VMA_H
#define ECHOS_VMA_H

#include <echos/types.h>

/*
 * A virtual memory area describes an anonymous user mapping: what range of
 * addresses the program owns and what it is allowed to do there. The page
 * tables still hold the truth about which pages physically exist; the area
 * list holds the truth about what *should* exist, which is what lets the
 * kernel answer "is this fault a lazy page or a bad address?" -- a question no
 * page table can answer on its own, because a page that was never touched
 * looks exactly like an address that was never valid.
 *
 * Areas are stored in a fixed array inside the process, sorted by address and
 * never overlapping. That keeps allocation out of the fault and mmap paths
 * entirely: a process can fail to map for lack of address space or lack of
 * frames, but never because the area metadata could not be allocated.
 */

#define VMA_NATIVE_MAX 64
#define VMA_MAX 768 /* glibc maps multiple segments per shared object */

/* mmap regions start well above the program image and grow upward. The stack
 * lives near the top of the lower half, so this window stays clear of it. */
#define VMA_BASE  0x0000100000000000ULL /* 16 TiB */
#define VMA_LIMIT 0x00007FFF00000000ULL /* below the user stack guard */

/* Area attributes. */
#define VMA_ANON   0x1u /* anonymous, zero-filled on first touch            */
#define VMA_LAZY   0x2u /* pages are created on demand, not up front        */
#define VMA_RESERVED 0x8u /* inaccessible until committed with mprotect */
#define VMA_SHARED 0x4u /* reserved: shared mappings are not implemented    */

struct vma_entry {
    uint64_t start; /* inclusive, page aligned        */
    uint64_t end;   /* exclusive, page aligned        */
    uint64_t prot;  /* VMM_WRITABLE / VMM_NO_EXECUTE  */
    uint32_t flags; /* VMA_ANON | VMA_LAZY            */
    uint32_t pad;
};

struct vma_space {
    struct vma_entry entries[VMA_MAX];
    uint32_t count;
    uint32_t limit;
};

/* Empty area list (a fresh address space owns no areas). */
void vma_space_init(struct vma_space *space);

/* Drop every area. Mappings themselves are the page tables' business. */
void vma_space_clear(struct vma_space *space);

/*
 * Add [start, start + length) with `prot`. Fails when the range is empty,
 * misaligned, outside the mappable window, overlaps an existing area, or the
 * list is full. Nothing changes on failure.
 */
bool vma_space_add(struct vma_space *space, uint64_t start, uint64_t length,
                   uint64_t prot, uint32_t flags);

/* The area containing `address`, or NULL. */
struct vma_entry *vma_space_find(struct vma_space *space, uint64_t address);
const struct vma_entry *vma_space_find_const(const struct vma_space *space,
                                             uint64_t address);

/*
 * Remove [start, start + length), splitting an area that straddles the hole
 * into two. Used by munmap. Fails (leaving the list untouched) only when the
 * split would need more entries than the list can hold.
 */
bool vma_space_remove(struct vma_space *space, uint64_t start, uint64_t length);

/*
 * First address at or above `hint` where `length` bytes fit without touching
 * any existing area, or 0 when the window is exhausted. Page granularity.
 */
uint64_t vma_space_find_gap(const struct vma_space *space, uint64_t hint,
                            uint64_t length);

/* Split and change only the requested pages. Contiguous private fragments
 * may be recombined. Returns the updated area or NULL on a hole or overflow. */
struct vma_entry *vma_space_protect(struct vma_space *space, uint64_t start,
                                    uint64_t length, uint64_t prot);

#endif /* ECHOS_VMA_H */
