/* EchOS — virtual memory manager (4-level paging, own page tables) */
#ifndef ECHOS_VMM_H
#define ECHOS_VMM_H

#include <limine.h>
#include <echos/types.h>

#define USER_SPACE_LIMIT (1ULL << 47) /* the lower canonical half */

#define VMM_PAGE_SIZE        4096ULL
#define VMM_HUGE_PAGE_SIZE   (2ULL * 1024 * 1024)

/* Page / table entry flags. */
#define VMM_PRESENT          (1ULL << 0)
#define VMM_WRITABLE         (1ULL << 1)
#define VMM_USER             (1ULL << 2)
#define VMM_WRITE_THROUGH    (1ULL << 3)
#define VMM_CACHE_DISABLE    (1ULL << 4)
#define VMM_HUGE             (1ULL << 7)
#define VMM_NO_EXECUTE       (1ULL << 63) /* needs EFER.NXE; dropped if the CPU lacks it */

/*
 * Copy-on-write marker (Milestone 11). Bit 9 is ignored by the MMU and
 * available to software, which is what lets the page-fault handler tell
 * "read-only because it is shared and will be copied on write" apart from
 * "read-only because the image asked for it" (text, rodata, mprotect).
 *
 * A page carrying VMM_COW is never writable at the same time: fork clears
 * the write bit in both the parent and the child, so the first store from
 * either side faults, and the handler gives that side a private copy.
 */
#define VMM_COW              (1ULL << 9)

/*
 * Device memory the physical allocator does not own (the framebuffer).
 *
 * A leaf carrying VMM_FOREIGN is never reference-counted: unmapping it must
 * not release a frame the boot loader handed out, and forking a process that
 * maps it (the graphics server) must copy the entry as it is instead of
 * trying to retain it. Only the graphics server ever maps such a page, so
 * sharing it between the parent and a forked child is exactly right.
 */
#define VMM_FOREIGN          (1ULL << 10)

/*
 * Shared memory a second process also maps (graphics surfaces). Bit 11 is
 * software only, like VMM_COW.
 *
 * A leaf carrying VMM_SHARED is never turned copy-on-write by fork: the
 * frames are the surface, so a private copy after a fork would silently
 * detach the writer from the compositor that reads the same frames. Fork
 * keeps the mapping writable and shared in both spaces instead.
 */
#define VMM_SHARED           (1ULL << 11)

/*
 * Device MMIO window: 512 MiB of uncached mappings, still empty at boot.
 * The window must not reach the top of the address space: base + size is
 * used as a bound and a window ending at 2^64 would compare against zero.
 */
#define VMM_MMIO_BASE 0xffffffffc0000000ULL
#define VMM_MMIO_SIZE (1ULL << 29)
#define VMM_MMIO_LIMIT (VMM_MMIO_BASE + VMM_MMIO_SIZE) /* 0xffffffffe0000000 */

/*
 * Scratch window used to prove that a freshly allocated frame can be
 * mapped, written, read back and unmapped. It is not backed by anything
 * permanently; the heap will live elsewhere.
 */
#define VMM_TEST_BASE 0xfffffffff0000000ULL

/*
 * Build a complete 4-level address space for the kernel:
 *   - the kernel image, page by page, with real text/rodata/data permissions
 *     (read-only + no-execute for data, no-write for rodata),
 *   - the direct map (HHDM) over every RAM region in the boot memory map.
 *
 * The new PML4 is not loaded until vmm_activate(), so mappings such as the
 * framebuffer can still be added while Limine's tables are live.
 *
 * Returns false when the machine uses 5-level paging (LA57), which this
 * implementation does not build tables for.
 */
bool vmm_init(const struct limine_memmap_response *memmap,
              uint64_t hhdm_offset,
              uint64_t kernel_physical_base,
              uint64_t kernel_virtual_base);

/* Map `size` bytes at exactly `virtual` (page aligned down, sizes rounded up). */
bool vmm_map_fixed(uint64_t virtual, uint64_t physical, uint64_t size,
                   uint64_t flags);

/* Map one 4 KiB page. */
bool vmm_map_page(uint64_t virtual, uint64_t physical, uint64_t flags);

/* Remove one 4 KiB mapping (kernel-only tables; no page freeing). */
void vmm_unmap_page(uint64_t virtual);

/*
 * Map a device aperture into the MMIO window with caching disabled and
 * return the virtual address that corresponds to `physical`, or 0 when the
 * window is exhausted.
 */
uint64_t vmm_map_mmio(uint64_t physical, uint64_t size);

/* Load the kernel's PML4 into CR3. Call once the tables are complete. */
void vmm_activate(void);

/* Direct-map translation helpers. */
uint64_t vmm_phys_to_virt(uint64_t physical);
uint64_t vmm_virt_to_phys(uint64_t virtual);

/* Loaded CR3 value at boot (physical address of the kernel PML4). */
uint64_t vmm_cr3(void);

/*
 * Per-process address spaces (Milestone 7, user mode).
 *
 * A user space is a fresh PML4 whose upper half is a *copy of the kernel's
 * PML4 entries* (256-511). Copying entries shares the lower tables, so a
 * mapping the kernel adds later under an existing PDPT/PD/PT frame -- the heap
 * growing, for example -- is visible in every space without re-synchronising.
 *
 * That holds because everything the kernel maps at boot (image, direct map,
 * framebuffer, MMIO window) happens before the first space is created, and the
 * 512 MiB heap grows inside PDPT[510], whose PD frame already exists. If a new
 * PDPT or PD frame were ever needed for the kernel half after cloning, older
 * spaces would not see it; vmm_create_space() does not handle that case.
 */

/* Physical PML4 of the kernel space (what CR3 holds outside user threads). */
uint64_t vmm_kernel_space(void);

/* PML4 physical address currently loaded in CR3. */
uint64_t vmm_current_space(void);

/* A new address space: kernel half shared, user half empty. 0 on failure. */
uint64_t vmm_create_space(void);

/* Map one page inside `space`, with the user bit on every level. */
bool vmm_space_map_page(uint64_t space, uint64_t virtual, uint64_t physical,
                        uint64_t flags);

/* Physical address a virtual address maps to in `space`; 0 when unmapped. */
uint64_t vmm_space_translate(uint64_t space, uint64_t virtual);

/*
 * The permission bits of the leaf mapping `virtual` in `space` (VMM_* flags),
 * or 0 when the page is not present. Used by the loader's tests to prove that
 * a segment really is writable, or really is non-executable.
 */
uint64_t vmm_space_page_flags(uint64_t space, uint64_t virtual);

/*
 * True when every page of [virtual, virtual + length) is present *and* marked
 * user-accessible in `space`. This is the check a syscall makes before it
 * touches a pointer it was handed by ring 3.
 */
bool vmm_space_user_range(uint64_t space, uint64_t virtual, uint64_t length);

/*
 * Copy every user page of `src` into `dst` (a fresh space from
 * vmm_create_space) with its original permissions, using newly allocated
 * frames. Used where a physical copy is required; fork no longer calls it.
 *
 * On failure `dst` holds a partial copy; the caller destroys it, which is
 * exactly what vmm_space_destroy() is for.
 */
bool vmm_space_clone(uint64_t dst, uint64_t src);

/*
 * Copy-on-write clone (Milestone 11), the fork path.
 *
 * Every writable user page is shared instead of copied: the frame is retained
 * (reference count + 1), mapped read-only plus VMM_COW in both spaces, and the
 * parent's own leaf entry loses its write bit too. Read-only pages (text,
 * rodata, a region mprotect made read-only) are shared read-only, without the
 * COW marker, and a store there is a real fault.
 *
 * The two spaces therefore share every frame until one of them writes, at
 * which point vmm_space_resolve_cow() gives that writer a private copy. Frames
 * stay alive until the last address space that maps them is destroyed.
 *
 * Rollback: a failure leaves `dst` partially populated (the caller destroys
 * it, dropping its references) and may leave some already-shared parent pages
 * marked read-only/COW. That state is still correct -- the next write just
 * copies a page that could have been written in place -- so no data is lost
 * and the parent keeps running.
 */
bool vmm_space_clone_cow(uint64_t dst, uint64_t src);

/*
 * Remove one user mapping from `space` and drop its frame reference. A no-op
 * when the page is not mapped. The TLB is invalidated when `space` is the one
 * loaded in CR3.
 */
/* Swap two prevalidated, populated user pages in the same space. */
void vmm_space_swap_pages(uint64_t space, uint64_t a, uint64_t b);
bool vmm_space_unmap_page(uint64_t space, uint64_t virtual);

/*
 * Change the permission bits of one user page, preserving its frame. When a
 * copy-on-write page is made writable the copy happens immediately
 * (vmm_space_resolve_cow), because simply setting the write bit would let two
 * spaces write the same frame.
 */
bool vmm_space_protect_page(uint64_t space, uint64_t virtual, uint64_t flags);

/*
 * Give `space` a private, writable copy of the copy-on-write page at
 * `virtual`: allocate a frame, copy the contents, replace the mapping and drop
 * the shared reference. Returns false when the page is not present, is not
 * marked COW, or the allocation failed (in which case nothing changed and the
 * fault must kill the process rather than corrupt a shared page).
 */
bool vmm_space_resolve_cow(uint64_t space, uint64_t virtual);

/* Allocate a zeroed frame and map it at `virtual` with `flags` (user bit on).
 * Used by demand paging: the page a lazy region promised on first touch. */
bool vmm_space_map_new_page(uint64_t space, uint64_t virtual, uint64_t flags);

/* True when the leaf mapping at `virtual` carries VMM_COW. */
bool vmm_space_is_cow(uint64_t space, uint64_t virtual);

/* True when the leaf mapping exists and is writable. */
bool vmm_space_is_writable(uint64_t space, uint64_t virtual);

/* Invalidate one virtual address in the TLB when `space` is current. */
void vmm_space_invalidate(uint64_t space, uint64_t virtual);

/* Rewrite the permission bits of a whole range, page by page. */
bool vmm_space_protect_range(uint64_t space, uint64_t virtual, uint64_t length,
                             uint64_t flags);

/* Free every user-half frame and table of `space`, then the PML4 itself. */
void vmm_space_destroy(uint64_t space);

/* Load `space` into CR3; 0 reloads the kernel space. */
void vmm_switch_space(uint64_t space);

/* Live user address spaces and frames currently owned by them. Because COW
 * sharing means one frame can be mapped in several spaces, the frame counter
 * counts mappings; the physical allocator's own counters are authoritative for
 * distinct frames. */
uint64_t vmm_user_space_count(void);
uint64_t vmm_user_frame_count(void);

/* Page-table frames owned by user spaces right now. */
uint64_t vmm_user_table_count(void);

/* True when the CPU supports NX and EFER.NXE has been enabled. */
bool vmm_nx_enabled(void);

/* Number of page-table frames allocated, and 4 KiB pages currently mapped. */
/* These two describe the kernel space only; user spaces are counted by
 * vmm_user_space_count() and vmm_user_frame_count(). */
uint64_t vmm_page_table_count(void);
uint64_t vmm_mapped_page_count(void);

#endif /* ECHOS_VMM_H */
