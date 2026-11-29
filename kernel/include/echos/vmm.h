/* EchOS — virtual memory manager (4-level paging, own page tables) */
#ifndef ECHOS_VMM_H
#define ECHOS_VMM_H

#include <limine.h>
#include <echos/types.h>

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
 * frames. The two spaces then share nothing writable: a store through one is
 * invisible to the other. Eager copying -- this kernel has no copy-on-write --
 * and the child's frames are charged to it like any other user page.
 *
 * On failure `dst` holds a partial copy; the caller destroys it, which is
 * exactly what vmm_space_destroy() is for. Returns false and leaves `dst`
 * untouched in that sense.
 */
bool vmm_space_clone(uint64_t dst, uint64_t src);

/* Free every user-half frame and table of `space`, then the PML4 itself. */
void vmm_space_destroy(uint64_t space);

/* Load `space` into CR3; 0 reloads the kernel space. */
void vmm_switch_space(uint64_t space);

/* Live user address spaces and frames currently owned by them. */
uint64_t vmm_user_space_count(void);
uint64_t vmm_user_frame_count(void);

/* True when the CPU supports NX and EFER.NXE has been enabled. */
bool vmm_nx_enabled(void);

/* Number of page-table frames allocated, and 4 KiB pages currently mapped. */
/* These two describe the kernel space only; user spaces are counted by
 * vmm_user_space_count() and vmm_user_frame_count(). */
uint64_t vmm_page_table_count(void);
uint64_t vmm_mapped_page_count(void);

#endif /* ECHOS_VMM_H */
