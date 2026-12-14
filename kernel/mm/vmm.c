/*
 * EchOS — virtual memory manager.
 *
 * The kernel builds its own 4-level page tables at boot instead of trusting
 * (and editing) the tables Limine leaves behind. A PML4 frame is taken from
 * the frame allocator, the kernel image is mapped with per-section
 * permissions, and every RAM region in the boot memory map is direct-mapped
 * at the HHDM offset so physical memory stays reachable by index.
 *
 * MMIO apertures are not part of either mapping; they are placed in a
 * dedicated uncached window with vmm_map_mmio(), which is what replaces the
 * Milestone 3 bootstrap mapping.
 *
 * Page-table frames are reached through the HHDM (the bootloader's tables
 * cover RAM while the kernel builds its own), so no recursive mapping is
 * needed.
 */

#include <limine.h>

#include <echos/vmm.h>
#include <echos/pmm.h>
#include <echos/types.h>
#include <echos/kprintf.h>
#include <echos/panic.h>

#define ENTRIES_PER_TABLE 512
#define ENTRY_ADDRESS_MASK 0x000FFFFFFFFFF000ULL
#define TABLE_FRAME_FLAGS (VMM_WRITABLE)

#define MSR_EFER       0xC0000080u
#define EFER_NXE       (1ULL << 11)
#define CR0_WRITE_PROTECT (1ULL << 16)
#define CR4_LA57       (1ULL << 12)

/* Section boundaries provided by linker/x86_64.ld. */
extern uint8_t __kernel_start[];
extern uint8_t __rodata_start[];
extern uint8_t __data_start[];
extern uint8_t __kernel_end[];

static uint64_t *kernel_pml4;
static uint64_t kernel_cr3;
static uint64_t hhdm_base;
static uint64_t table_count;
static uint64_t mapped_page_count;
static uint64_t mmio_next = VMM_MMIO_BASE;
static bool nx_supported;
static bool tables_active;

static void flush_tlb(void) {
    if (tables_active) {
        uint64_t cr3;
        __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
        __asm__ volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
    }
}

static void invalidate_page(uint64_t virtual) {
    if (tables_active) {
        __asm__ volatile("invlpg (%0)" : : "r"(virtual) : "memory");
    }
}

static bool cpu_has_nx(void) {
    uint32_t max_extended;
    __asm__ volatile("cpuid" : "=a"(max_extended) : "a"(0x80000000u), "c"(0));
    if (max_extended < 0x80000001u) {
        return false;
    }
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                             : "a"(0x80000001u), "c"(0));
    return (d & (1u << 20)) != 0; /* EDX.NX */
}

static void enable_nx_and_write_protect(void) {
    if (nx_supported) {
        uint32_t low, high;
        __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(MSR_EFER));
        uint64_t efer = ((uint64_t)high << 32) | low;
        efer |= EFER_NXE;
        __asm__ volatile("wrmsr" : : "c"(MSR_EFER),
                         "a"((uint32_t)efer), "d"((uint32_t)(efer >> 32)));
    }

    uint64_t cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= CR0_WRITE_PROTECT; /* honour read-only pages in ring 0 too */
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");
}

static uint64_t allocate_table_frame(void) {
    uint64_t frame = pmm_alloc_frame();
    if (frame == 0) {
        panic("out of physical memory while building page tables");
    }
    uint64_t *table = (uint64_t *)(frame + hhdm_base);
    for (uint64_t i = 0; i < ENTRIES_PER_TABLE; i++) {
        table[i] = 0;
    }
    table_count++;
    return frame;
}

/* Follow one table entry, allocating the next level when it is missing. */
static uint64_t *next_level(uint64_t *table, uint64_t index) {
    uint64_t entry = table[index];

    if ((entry & VMM_PRESENT) == 0) {
        uint64_t frame = allocate_table_frame();
        table[index] = frame | VMM_PRESENT | TABLE_FRAME_FLAGS;
        return (uint64_t *)(frame + hhdm_base);
    }
    if ((entry & VMM_HUGE) != 0) {
        return NULL; /* a huge page is already mapped here; refuse to split */
    }
    return (uint64_t *)((entry & ENTRY_ADDRESS_MASK) + hhdm_base);
}

static uint64_t leaf_flags(uint64_t flags) {
    if (!nx_supported) {
        flags &= ~VMM_NO_EXECUTE;
    }
    return (flags & (VMM_WRITABLE | VMM_USER | VMM_WRITE_THROUGH |
                     VMM_CACHE_DISABLE | VMM_NO_EXECUTE | VMM_COW |
                     VMM_FOREIGN | VMM_SHARED)) |
           VMM_PRESENT;
}

bool vmm_map_page(uint64_t virtual, uint64_t physical, uint64_t flags) {
    if (kernel_pml4 == NULL) {
        return false;
    }
    if (((virtual | physical) & (VMM_PAGE_SIZE - 1)) != 0) {
        return false;
    }

    uint64_t *pdpt = next_level(kernel_pml4, (virtual >> 39) & 0x1FF);
    if (pdpt == NULL) {
        return false;
    }
    uint64_t *pd = next_level(pdpt, (virtual >> 30) & 0x1FF);
    if (pd == NULL) {
        return false;
    }
    uint64_t *pt = next_level(pd, (virtual >> 21) & 0x1FF);
    if (pt == NULL) {
        return false;
    }

    uint64_t *slot = &pt[(virtual >> 12) & 0x1FF];
    if ((*slot & VMM_PRESENT) == 0) {
        mapped_page_count++;
    }
    *slot = (physical & ENTRY_ADDRESS_MASK) | leaf_flags(flags);
    invalidate_page(virtual);
    return true;
}

static bool vmm_map_huge(uint64_t virtual, uint64_t physical, uint64_t flags) {
    if (kernel_pml4 == NULL) {
        return false;
    }
    if (((virtual | physical) & (VMM_HUGE_PAGE_SIZE - 1)) != 0) {
        return false;
    }

    uint64_t *pdpt = next_level(kernel_pml4, (virtual >> 39) & 0x1FF);
    if (pdpt == NULL) {
        return false;
    }
    uint64_t *pd = next_level(pdpt, (virtual >> 30) & 0x1FF);
    if (pd == NULL) {
        return false;
    }

    uint64_t *slot = &pd[(virtual >> 21) & 0x1FF];
    if ((*slot & VMM_PRESENT) != 0) {
        return false; /* do not silently replace existing mappings */
    }
    *slot = (physical & ENTRY_ADDRESS_MASK) | leaf_flags(flags) | VMM_HUGE;
    mapped_page_count += 512;
    invalidate_page(virtual);
    return true;
}

bool vmm_map_fixed(uint64_t virtual, uint64_t physical, uint64_t size,
                   uint64_t flags) {
    if (size == 0) {
        return true;
    }

    uint64_t offset = virtual & (VMM_PAGE_SIZE - 1);
    uint64_t start_virtual = virtual - offset;
    uint64_t start_physical = physical - offset;
    uint64_t total = size + offset;
    uint64_t pages = (total + VMM_PAGE_SIZE - 1) / VMM_PAGE_SIZE;

    for (uint64_t page = 0; page < pages; page++) {
        if (!vmm_map_page(start_virtual + page * VMM_PAGE_SIZE,
                          start_physical + page * VMM_PAGE_SIZE, flags)) {
            return false;
        }
    }
    return true;
}

void vmm_unmap_page(uint64_t virtual) {
    if (kernel_pml4 == NULL || (virtual & (VMM_PAGE_SIZE - 1)) != 0) {
        return;
    }

    uint64_t *pdpt_entry = &kernel_pml4[(virtual >> 39) & 0x1FF];
    if ((*pdpt_entry & VMM_PRESENT) == 0 || (*pdpt_entry & VMM_HUGE) != 0) {
        return;
    }
    uint64_t *pdpt = (uint64_t *)((*pdpt_entry & ENTRY_ADDRESS_MASK) + hhdm_base);

    uint64_t *pd_entry = &pdpt[(virtual >> 30) & 0x1FF];
    if ((*pd_entry & VMM_PRESENT) == 0 || (*pd_entry & VMM_HUGE) != 0) {
        return;
    }
    uint64_t *pd = (uint64_t *)((*pd_entry & ENTRY_ADDRESS_MASK) + hhdm_base);

    uint64_t *pt_entry = &pd[(virtual >> 21) & 0x1FF];
    if ((*pt_entry & VMM_PRESENT) == 0 || (*pt_entry & VMM_HUGE) != 0) {
        return;
    }
    uint64_t *pt = (uint64_t *)((*pt_entry & ENTRY_ADDRESS_MASK) + hhdm_base);

    uint64_t *slot = &pt[(virtual >> 12) & 0x1FF];
    if ((*slot & VMM_PRESENT) != 0) {
        *slot = 0;
        mapped_page_count--;
        invalidate_page(virtual);
    }
}

uint64_t vmm_map_mmio(uint64_t physical, uint64_t size) {
    uint64_t offset = physical & (VMM_PAGE_SIZE - 1);
    uint64_t start = mmio_next;
    uint64_t total = ((size + offset + VMM_PAGE_SIZE - 1) / VMM_PAGE_SIZE) *
                     VMM_PAGE_SIZE;

    if (size == 0 || total > VMM_MMIO_LIMIT - start) {
        return 0;
    }
    if (!vmm_map_fixed(start, physical - offset, total,
                       VMM_WRITABLE | VMM_WRITE_THROUGH |
                           VMM_CACHE_DISABLE | VMM_NO_EXECUTE)) {
        return 0;
    }
    mmio_next = start + total;
    return start + offset;
}

static uint64_t kernel_physical(uint64_t symbol, uint64_t kernel_physical_base,
                                uint64_t kernel_virtual_base) {
    return symbol - kernel_virtual_base + kernel_physical_base;
}

static void map_kernel_range(uint8_t *start, uint8_t *end, uint64_t flags,
                             uint64_t kernel_physical_base,
                             uint64_t kernel_virtual_base) {
    uint64_t begin = (uint64_t)start;
    uint64_t finish = (uint64_t)end;

    for (uint64_t address = begin; address < finish; address += VMM_PAGE_SIZE) {
        uint64_t physical = kernel_physical(address, kernel_physical_base,
                                            kernel_virtual_base);
        if (!vmm_map_page(address, physical, flags)) {
            panic("failed to map the kernel image");
        }
    }
}

static bool hhdm_mappable(uint64_t type) {
    switch (type) {
        case LIMINE_MEMMAP_USABLE:
        case LIMINE_MEMMAP_ACPI_RECLAIMABLE:
        case LIMINE_MEMMAP_ACPI_NVS:
        case LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE:
        case LIMINE_MEMMAP_EXECUTABLE_AND_MODULES:
        case LIMINE_MEMMAP_RESERVED_MAPPED:
            return true;
        default:
            /* RESERVED covers MMIO apertures; BAD_MEMORY and FRAMEBUFFER are
             * mapped separately (or not at all). Mapping them as cacheable
             * RAM would be wrong, so they are left out. */
            return false;
    }
}

/*
 * Direct-map one RAM region. The aligned middle uses 2 MiB pages, the
 * unaligned head and tail use 4 KiB pages, so the mapping never spills into
 * a neighbouring (possibly MMIO) range.
 */
static void map_hhdm_range(uint64_t base, uint64_t length) {
    uint64_t begin = base;
    uint64_t end = base + length;
    uint64_t flags = VMM_WRITABLE | VMM_NO_EXECUTE;

    while (begin < end) {
        if ((begin & (VMM_HUGE_PAGE_SIZE - 1)) == 0 &&
            end - begin >= VMM_HUGE_PAGE_SIZE) {
            if (!vmm_map_huge(hhdm_base + begin, begin, flags)) {
                panic("failed to direct-map physical memory");
            }
            begin += VMM_HUGE_PAGE_SIZE;
            continue;
        }
        uint64_t stop = end;
        uint64_t next_huge = (begin + VMM_HUGE_PAGE_SIZE) &
                             ~(VMM_HUGE_PAGE_SIZE - 1);
        if ((begin & (VMM_HUGE_PAGE_SIZE - 1)) != 0 && next_huge < end) {
            stop = next_huge;
        }
        for (uint64_t address = begin; address < stop; address += VMM_PAGE_SIZE) {
            if (!vmm_map_page(hhdm_base + address, address, flags)) {
                panic("failed to direct-map physical memory");
            }
        }
        begin = stop;
    }
}

bool vmm_init(const struct limine_memmap_response *memmap,
              uint64_t hhdm_offset,
              uint64_t kernel_physical_base,
              uint64_t kernel_virtual_base) {
    uint64_t cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    if ((cr4 & CR4_LA57) != 0) {
        kprintf("VMM         : 5-level paging is active, which this VMM "
                "does not support\n");
        return false;
    }
    if (memmap == NULL) {
        return false;
    }

    hhdm_base = hhdm_offset;
    nx_supported = cpu_has_nx();
    enable_nx_and_write_protect();

    kernel_cr3 = allocate_table_frame();
    kernel_pml4 = (uint64_t *)(kernel_cr3 + hhdm_base);

    /*
     * The kernel image, with the permissions the linker script asked for:
     * text RX, rodata read-only, data/bss writable and non-executable.
     */
    map_kernel_range(__kernel_start, __rodata_start, 0,
                     kernel_physical_base, kernel_virtual_base);
    map_kernel_range(__rodata_start, __data_start, VMM_NO_EXECUTE,
                     kernel_physical_base, kernel_virtual_base);
    map_kernel_range(__data_start, __kernel_end,
                     VMM_WRITABLE | VMM_NO_EXECUTE,
                     kernel_physical_base, kernel_virtual_base);

    /* Direct map of every RAM region the bootloader described. */
    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        const struct limine_memmap_entry *entry = memmap->entries[i];
        if (entry == NULL || entry->length == 0 || !hhdm_mappable(entry->type)) {
            continue;
        }
        map_hhdm_range(entry->base, entry->length);
    }

    flush_tlb();
    return true;
}

void vmm_activate(void) {
    if (kernel_cr3 == 0) {
        panic("tried to activate missing page tables");
    }
    tables_active = true;
    __asm__ volatile("mov %0, %%cr3" : : "r"(kernel_cr3) : "memory");
}

uint64_t vmm_phys_to_virt(uint64_t physical) {
    return physical + hhdm_base;
}

uint64_t vmm_virt_to_phys(uint64_t virtual) {
    if (kernel_pml4 == NULL) {
        return 0;
    }

    uint64_t pml4e = kernel_pml4[(virtual >> 39) & 0x1FF];
    if ((pml4e & VMM_PRESENT) == 0 || (pml4e & VMM_HUGE) != 0) {
        return 0;
    }
    uint64_t *pdpt = (uint64_t *)((pml4e & ENTRY_ADDRESS_MASK) + hhdm_base);

    uint64_t pdpte = pdpt[(virtual >> 30) & 0x1FF];
    if ((pdpte & VMM_PRESENT) == 0) {
        return 0;
    }
    if ((pdpte & VMM_HUGE) != 0) { /* 1 GiB page */
        return (pdpte & ENTRY_ADDRESS_MASK & ~0x3FFFFFFFULL) |
               (virtual & 0x3FFFFFFFULL);
    }
    uint64_t *pd = (uint64_t *)((pdpte & ENTRY_ADDRESS_MASK) + hhdm_base);

    uint64_t pde = pd[(virtual >> 21) & 0x1FF];
    if ((pde & VMM_PRESENT) == 0) {
        return 0;
    }
    if ((pde & VMM_HUGE) != 0) { /* 2 MiB page */
        return (pde & ENTRY_ADDRESS_MASK & ~(VMM_HUGE_PAGE_SIZE - 1)) |
               (virtual & (VMM_HUGE_PAGE_SIZE - 1));
    }
    uint64_t *pt = (uint64_t *)((pde & ENTRY_ADDRESS_MASK) + hhdm_base);

    uint64_t pte = pt[(virtual >> 12) & 0x1FF];
    if ((pte & VMM_PRESENT) == 0) {
        return 0;
    }
    return (pte & ENTRY_ADDRESS_MASK) | (virtual & (VMM_PAGE_SIZE - 1));
}

uint64_t vmm_cr3(void) {
    return kernel_cr3;
}

bool vmm_nx_enabled(void) {
    return nx_supported;
}

uint64_t vmm_page_table_count(void) {
    return table_count;
}

uint64_t vmm_mapped_page_count(void) {
    return mapped_page_count;
}

/* ------------------------------------------------------------------------- */
/* Per-process address spaces (Milestone 7, user mode)                       */
/* ------------------------------------------------------------------------- */

static uint64_t user_spaces;
static uint64_t user_frames;
static uint64_t user_tables;


static uint64_t *space_root(uint64_t space) {
    return (uint64_t *)(space + hhdm_base);
}

/* Defined below; the copy-on-write and protection paths need them first. */
static uint64_t *space_leaf_slot(uint64_t space, uint64_t virtual);
static void release_user_frame(uint64_t entry);
static void release_user_table(uint64_t entry);

/*
 * Follow one entry of a *user* space, allocating the next level when it is
 * missing. Unlike next_level(), the entries it creates carry VMM_USER: the
 * processor checks the user bit at every level, so a leaf is unreachable from
 * ring 3 unless all four levels allow it.
 */
static uint64_t *space_next_level(uint64_t *table, uint64_t index) {
    uint64_t entry = table[index];

    if ((entry & VMM_PRESENT) == 0) {
        uint64_t frame = allocate_table_frame();
        table[index] = frame | VMM_PRESENT | VMM_WRITABLE | VMM_USER;
        user_frames++;
        user_tables++;
        return (uint64_t *)(frame + hhdm_base);
    }
    if ((entry & VMM_HUGE) != 0) {
        return NULL; /* a huge page already covers this range */
    }
    return (uint64_t *)((entry & ENTRY_ADDRESS_MASK) + hhdm_base);
}

uint64_t vmm_kernel_space(void) {
    return kernel_cr3;
}

uint64_t vmm_current_space(void) {
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    return cr3 & ENTRY_ADDRESS_MASK;
}

void vmm_switch_space(uint64_t space) {
    uint64_t cr3 = (space == 0) ? kernel_cr3 : space;
    if (cr3 == 0) {
        return;
    }
    /*
     * The kernel half is identical in every space, so this is safe from any
     * point in kernel code: the instruction being executed, the kernel stack
     * (heap) and the kernel data are mapped in all of them.
     */
    __asm__ volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
}

uint64_t vmm_create_space(void) {
    if (kernel_pml4 == NULL) {
        return 0;
    }

    uint64_t frame = pmm_alloc_frame();
    if (frame == 0) {
        return 0;
    }

    uint64_t *pml4 = (uint64_t *)(frame + hhdm_base);
    for (uint64_t i = 0; i < ENTRIES_PER_TABLE; i++) {
        pml4[i] = 0;
    }

    /* The upper half is the kernel's, entry for entry: same tables, shared. */
    for (uint64_t i = ENTRIES_PER_TABLE / 2; i < ENTRIES_PER_TABLE; i++) {
        pml4[i] = kernel_pml4[i];
    }

    user_spaces++;
    user_frames++;
    user_tables++;
    return frame;
}

bool vmm_space_map_page(uint64_t space, uint64_t virtual, uint64_t physical,
                        uint64_t flags) {
    if (space == 0 || kernel_pml4 == NULL) {
        return false;
    }
    if (((virtual | physical) & (VMM_PAGE_SIZE - 1)) != 0) {
        return false;
    }
    if (virtual >= USER_SPACE_LIMIT) {
        return false; /* user mappings live in the lower half only */
    }

    uint64_t *pdpt = space_next_level(space_root(space), (virtual >> 39) & 0x1FF);
    if (pdpt == NULL) {
        return false;
    }
    uint64_t *pd = space_next_level(pdpt, (virtual >> 30) & 0x1FF);
    if (pd == NULL) {
        return false;
    }
    uint64_t *pt = space_next_level(pd, (virtual >> 21) & 0x1FF);
    if (pt == NULL) {
        return false;
    }

    uint64_t *slot = &pt[(virtual >> 12) & 0x1FF];
    if ((*slot & VMM_PRESENT) != 0) {
        /* Refuse rather than overwrite: the frame already there would leak. */
        return false;
    }
    *slot = (physical & ENTRY_ADDRESS_MASK) | leaf_flags(flags) | VMM_USER;
    if ((flags & VMM_FOREIGN) == 0) {
        /* Device memory is not the allocator's: it is not counted as a user
         * frame, and it must never be released. */
        user_frames++;
    }

    /*
     * Normally a space is populated before it is ever loaded, but if this is
     * the space CR3 already holds the old translation must go. A present ->
     * present change is the only case at risk; a fresh mapping of a page the
     * TLB has never seen needs no flush.
     */
    if (space == vmm_current_space()) {
        invalidate_page(virtual);
    }
    return true;
}

/* Leaf entry covering `virtual` in `space`, or 0 when nothing is present.
 *
 * User spaces are built from 4 KiB pages only, so a huge entry at an upper
 * level means the tables were not built here. Reporting it as unmapped is the
 * safe answer: translating it with a 2 MiB mask when it might be a 1 GiB leaf
 * would hand back an address that is simply wrong.
 */
static uint64_t space_leaf_entry(uint64_t space, uint64_t virtual) {
    if (space == 0 || virtual >= USER_SPACE_LIMIT) {
        return 0;
    }

    uint64_t entry = space_root(space)[(virtual >> 39) & 0x1FF];
    if ((entry & VMM_PRESENT) == 0) {
        return 0;
    }
    uint64_t *pdpt = (uint64_t *)((entry & ENTRY_ADDRESS_MASK) + hhdm_base);

    entry = pdpt[(virtual >> 30) & 0x1FF];
    if ((entry & VMM_PRESENT) == 0 || (entry & VMM_HUGE) != 0) {
        return 0;
    }
    uint64_t *pd = (uint64_t *)((entry & ENTRY_ADDRESS_MASK) + hhdm_base);

    entry = pd[(virtual >> 21) & 0x1FF];
    if ((entry & VMM_PRESENT) == 0 || (entry & VMM_HUGE) != 0) {
        return 0;
    }
    uint64_t *pt = (uint64_t *)((entry & ENTRY_ADDRESS_MASK) + hhdm_base);

    return pt[(virtual >> 12) & 0x1FF];
}

uint64_t vmm_space_translate(uint64_t space, uint64_t virtual) {
    if (space == 0 || virtual >= USER_SPACE_LIMIT) {
        return 0;
    }

    uint64_t entry = space_leaf_entry(space, virtual);
    if ((entry & VMM_PRESENT) == 0) {
        return 0;
    }
    return (entry & ENTRY_ADDRESS_MASK) | (virtual & (VMM_PAGE_SIZE - 1));
}

uint64_t vmm_space_page_flags(uint64_t space, uint64_t virtual) {
    if (space == 0 || virtual >= USER_SPACE_LIMIT) {
        return 0;
    }
    uint64_t entry = space_leaf_entry(space, virtual);
    if ((entry & VMM_PRESENT) == 0) {
        return 0;
    }
    return entry & ~ENTRY_ADDRESS_MASK;
}

bool vmm_space_user_range(uint64_t space, uint64_t virtual, uint64_t length) {
    if (space == 0 || length == 0) {
        return false;
    }

    uint64_t first = virtual & ~(VMM_PAGE_SIZE - 1);
    uint64_t last = (virtual + length - 1);
    if (last < virtual) {
        return false; /* the range wrapped */
    }
    last &= ~(VMM_PAGE_SIZE - 1);
    if (last >= USER_SPACE_LIMIT) {
        return false;
    }

    for (uint64_t page = first;; page += VMM_PAGE_SIZE) {
        uint64_t entry = space_leaf_entry(space, page);
        if ((entry & VMM_PRESENT) == 0 || (entry & VMM_USER) == 0) {
            return false;
        }
        if (page == last) {
            break;
        }
    }
    return true;
}

void vmm_space_invalidate(uint64_t space, uint64_t virtual) {
    if (space == vmm_current_space()) {
        invalidate_page(virtual);
    }
}

bool vmm_space_resolve_cow(uint64_t space, uint64_t virtual) {
    uint64_t *slot = space_leaf_slot(space, virtual & ~(VMM_PAGE_SIZE - 1));
    if (slot == NULL) {
        return false;
    }
    uint64_t entry = *slot;
    if ((entry & VMM_PRESENT) == 0 || (entry & VMM_COW) == 0) {
        return false;
    }

    uint64_t shared = entry & ENTRY_ADDRESS_MASK;
    uint64_t frame = pmm_alloc_frame();
    if (frame == 0) {
        return false;
    }

    const uint64_t *source = (const uint64_t *)vmm_phys_to_virt(shared);
    uint64_t *target = (uint64_t *)vmm_phys_to_virt(frame);
    for (uint64_t i = 0; i < VMM_PAGE_SIZE / sizeof(uint64_t); i++) {
        target[i] = source[i];
    }

    uint64_t flags = (entry & ~ENTRY_ADDRESS_MASK & ~VMM_COW) | VMM_WRITABLE;
    *slot = frame | flags;
    vmm_space_invalidate(space, virtual & ~(VMM_PAGE_SIZE - 1));

    /* Drop this space's reference to the page it no longer shares. */
    pmm_free_frame(shared);
    return true;
}

bool vmm_space_is_cow(uint64_t space, uint64_t virtual) {
    uint64_t flags = vmm_space_page_flags(space, virtual);
    return (flags & VMM_COW) != 0;
}

bool vmm_space_is_writable(uint64_t space, uint64_t virtual) {
    uint64_t flags = vmm_space_page_flags(space, virtual);
    return (flags & VMM_WRITABLE) != 0;
}

void vmm_space_swap_pages(uint64_t space, uint64_t a, uint64_t b) {
    uint64_t *left = space_leaf_slot(space, a);
    uint64_t *right = space_leaf_slot(space, b);
    uint64_t saved = *left;
    *left = *right;
    *right = saved;
    vmm_space_invalidate(space, a);
    vmm_space_invalidate(space, b);
}

bool vmm_space_unmap_page(uint64_t space, uint64_t virtual) {
    uint64_t *slot = space_leaf_slot(space, virtual);
    if (slot == NULL || (*slot & VMM_PRESENT) == 0) {
        return false;
    }
    uint64_t frame = *slot & ENTRY_ADDRESS_MASK;
    uint64_t flags = *slot;
    *slot = 0;
    vmm_space_invalidate(space, virtual);
    if ((flags & VMM_FOREIGN) != 0) {
        /* The framebuffer belongs to the firmware, not to this allocator. */
        return true;
    }
    if (user_frames != 0) {
        user_frames--;
    }
    pmm_free_frame(frame);
    return true;
}

bool vmm_space_protect_page(uint64_t space, uint64_t virtual, uint64_t flags) {
    uint64_t *slot = space_leaf_slot(space, virtual);
    if (slot == NULL || (*slot & VMM_PRESENT) == 0) {
        return false;
    }

    /*
     * Making a shared page writable means giving this space its own copy:
     * turning on the write bit in place would let two address spaces write the
     * same frame, which is exactly what copy-on-write exists to prevent.
     *
     * A COW page whose frame now has a single reference is a special case: no
     * other space maps it any more (the child exited, or exec replaced the
     * other address space), so there is nothing to protect and the copy would
     * be pure waste. Clearing the marker and granting the write is then the
     * correct and cheaper outcome. This is what mprotect(PROT_WRITE) after a
     * child exits relies on.
     */
    if ((flags & VMM_WRITABLE) && !(*slot & (VMM_SHARED | VMM_FOREIGN))) {
        uint64_t shared = *slot & ENTRY_ADDRESS_MASK;
        if (pmm_frame_refcount(shared) > 1) {
            /* A private page that was read-only at fork has no COW bit,
             * but granting write access still requires a private copy. */
            uint64_t previous = *slot;
            *slot |= VMM_COW;
            if (!vmm_space_resolve_cow(space, virtual)) {
                *slot = previous;
                return false;
            }
            slot = space_leaf_slot(space, virtual);
            if (slot == NULL) {
                return false;
            }
        }
    }

    uint64_t frame = *slot & ENTRY_ADDRESS_MASK;
    uint64_t keep = *slot & ~ENTRY_ADDRESS_MASK &
                    ~(VMM_WRITABLE | VMM_NO_EXECUTE | VMM_COW);
    *slot = frame | keep | leaf_flags(flags) | VMM_USER;
    vmm_space_invalidate(space, virtual);
    return true;
}

bool vmm_space_protect_range(uint64_t space, uint64_t virtual, uint64_t length,
                             uint64_t flags) {
    if (length == 0 || virtual + length < virtual) {
        return false;
    }
    uint64_t first = virtual & ~(VMM_PAGE_SIZE - 1);
    uint64_t last = (virtual + length - 1) & ~(VMM_PAGE_SIZE - 1);
    for (uint64_t page = first;; page += VMM_PAGE_SIZE) {
        if (!vmm_space_protect_page(space, page, flags)) {
            return false;
        }
        if (page == last) {
            break;
        }
    }
    return true;
}

bool vmm_space_map_new_page(uint64_t space, uint64_t virtual, uint64_t flags) {
    virtual &= ~(VMM_PAGE_SIZE - 1);
    uint64_t frame = pmm_alloc_frame();
    if (frame == 0) {
        return false;
    }
    uint64_t *words = (uint64_t *)vmm_phys_to_virt(frame);
    for (uint64_t i = 0; i < VMM_PAGE_SIZE / sizeof(uint64_t); i++) {
        words[i] = 0;
    }
    if (!vmm_space_map_page(space, virtual, frame, flags)) {
        pmm_free_frame(frame);
        return false;
    }
    return true;
}

bool vmm_space_clone(uint64_t dst, uint64_t src) {
    if (dst == 0 || src == 0 || dst == src || kernel_pml4 == NULL) {
        return false;
    }

    uint64_t *root = space_root(src);

    for (uint64_t pml4_index = 0; pml4_index < ENTRIES_PER_TABLE / 2;
         pml4_index++) {
        uint64_t pml4_entry = root[pml4_index];
        if ((pml4_entry & VMM_PRESENT) == 0 ||
            (pml4_entry & VMM_HUGE) != 0) {
            continue;
        }
        uint64_t *pdpt =
            (uint64_t *)((pml4_entry & ENTRY_ADDRESS_MASK) + hhdm_base);

        for (uint64_t pdpt_index = 0; pdpt_index < ENTRIES_PER_TABLE;
             pdpt_index++) {
            uint64_t pdpt_entry = pdpt[pdpt_index];
            if ((pdpt_entry & VMM_PRESENT) == 0 ||
                (pdpt_entry & VMM_HUGE) != 0) {
                continue;
            }
            uint64_t *pd =
                (uint64_t *)((pdpt_entry & ENTRY_ADDRESS_MASK) + hhdm_base);

            for (uint64_t pd_index = 0; pd_index < ENTRIES_PER_TABLE;
                 pd_index++) {
                uint64_t pd_entry = pd[pd_index];
                if ((pd_entry & VMM_PRESENT) == 0 ||
                    (pd_entry & VMM_HUGE) != 0) {
                    continue;
                }
                uint64_t *pt =
                    (uint64_t *)((pd_entry & ENTRY_ADDRESS_MASK) + hhdm_base);

                for (uint64_t pt_index = 0; pt_index < ENTRIES_PER_TABLE;
                     pt_index++) {
                    uint64_t entry = pt[pt_index];
                    if ((entry & VMM_PRESENT) == 0) {
                        continue;
                    }

                    uint64_t virtual = (pml4_index << 39) |
                                       (pdpt_index << 30) |
                                       (pd_index << 21) | (pt_index << 12);
                    uint64_t flags = entry & (VMM_WRITABLE |
                                              VMM_WRITE_THROUGH |
                                              VMM_CACHE_DISABLE |
                                              VMM_NO_EXECUTE);

                    uint64_t frame = pmm_alloc_frame();
                    if (frame == 0) {
                        return false;
                    }
                    const uint64_t *source =
                        (const uint64_t *)vmm_phys_to_virt(
                            entry & ENTRY_ADDRESS_MASK);
                    uint64_t *target = (uint64_t *)vmm_phys_to_virt(frame);
                    for (uint64_t i = 0; i < VMM_PAGE_SIZE / sizeof(uint64_t);
                         i++) {
                        target[i] = source[i];
                    }
                    if (!vmm_space_map_page(dst, virtual, frame, flags)) {
                        pmm_free_frame(frame);
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

bool vmm_space_clone_cow(uint64_t dst, uint64_t src) {
    if (dst == 0 || src == 0 || dst == src || kernel_pml4 == NULL) {
        return false;
    }

    uint64_t *root = space_root(src);

    for (uint64_t pml4_index = 0; pml4_index < ENTRIES_PER_TABLE / 2;
         pml4_index++) {
        uint64_t pml4_entry = root[pml4_index];
        if ((pml4_entry & VMM_PRESENT) == 0 ||
            (pml4_entry & VMM_HUGE) != 0) {
            continue;
        }
        uint64_t *pdpt =
            (uint64_t *)((pml4_entry & ENTRY_ADDRESS_MASK) + hhdm_base);

        for (uint64_t pdpt_index = 0; pdpt_index < ENTRIES_PER_TABLE;
             pdpt_index++) {
            uint64_t pdpt_entry = pdpt[pdpt_index];
            if ((pdpt_entry & VMM_PRESENT) == 0 ||
                (pdpt_entry & VMM_HUGE) != 0) {
                continue;
            }
            uint64_t *pd =
                (uint64_t *)((pdpt_entry & ENTRY_ADDRESS_MASK) + hhdm_base);

            for (uint64_t pd_index = 0; pd_index < ENTRIES_PER_TABLE;
                 pd_index++) {
                uint64_t pd_entry = pd[pd_index];
                if ((pd_entry & VMM_PRESENT) == 0 ||
                    (pd_entry & VMM_HUGE) != 0) {
                    continue;
                }
                uint64_t *pt =
                    (uint64_t *)((pd_entry & ENTRY_ADDRESS_MASK) + hhdm_base);

                for (uint64_t pt_index = 0; pt_index < ENTRIES_PER_TABLE;
                     pt_index++) {
                    uint64_t entry = pt[pt_index];
                    if ((entry & VMM_PRESENT) == 0) {
                        continue;
                    }

                    uint64_t virtual = (pml4_index << 39) |
                                       (pdpt_index << 30) |
                                       (pd_index << 21) | (pt_index << 12);
                    uint64_t flags = entry & (VMM_WRITABLE |
                                              VMM_WRITE_THROUGH |
                                              VMM_CACHE_DISABLE |
                                              VMM_NO_EXECUTE | VMM_COW |
                                              VMM_FOREIGN | VMM_SHARED);
                    uint64_t frame = entry & ENTRY_ADDRESS_MASK;

                    if ((flags & VMM_FOREIGN) != 0) {
                        /* Device memory: the same page with the same
                         * permissions in both spaces, never retained or
                         * COW-protected, because it has no frame owner. */
                        if (!vmm_space_map_page(dst, virtual, frame, flags)) {
                            return false;
                        }
                        continue;
                    }

                    if ((flags & VMM_SHARED) != 0) {
                        /*
                         * A shared surface: the child maps the same frames
                         * and both sides stay writable. Making it copy-on-write
                         * would give one side a private copy, and the pixels it
                         * drew after the fork would never reach the process
                         * that reads the surface.
                         */
                        if (!pmm_frame_retain(frame)) {
                            return false;
                        }
                        if (!vmm_space_map_page(dst, virtual, frame, flags)) {
                            pmm_free_frame(frame);
                            return false;
                        }
                        continue;
                    }

                    if (!pmm_frame_retain(frame)) {
                        /*
                         * A user leaf whose frame cannot be retained is a
                         * kernel bug (a leaf always owns a reference). Refuse
                         * the fork rather than silently map a frame the child
                         * does not own.
                         */
                        return false;
                    }

                    bool writable = (flags & VMM_WRITABLE) != 0;
                    uint64_t child_flags = flags;
                    if (writable) {
                        child_flags = (flags & ~VMM_WRITABLE) | VMM_COW;
                    }

                    if (!vmm_space_map_page(dst, virtual, frame, child_flags)) {
                        pmm_free_frame(frame);
                        return false;
                    }

                    /*
                     * Only now downgrade the parent: if the child's mapping
                     * failed above, the parent keeps its writable mapping and
                     * nothing is shared.
                     */
                    if (writable) {
                        pt[pt_index] = frame | child_flags | VMM_USER |
                                       VMM_PRESENT;
                        invalidate_page(virtual);
                    }
                }
            }
        }
    }
    return true;
}

/* Return one frame owned by a user space to the allocator. The frame's
 * reference count decides whether this really frees it: a page shared with a
 * parent (copy-on-write) or with a sibling (shared read-only text) survives
 * until its last owner is destroyed. */
static void release_user_frame(uint64_t entry) {
    if ((entry & VMM_PRESENT) == 0 || (entry & VMM_FOREIGN) != 0) {
        return;
    }
    pmm_free_frame(entry & ENTRY_ADDRESS_MASK);
    if (user_frames != 0) {
        user_frames--;
    }
}

/* Release one page-table frame owned by a user space. */
static void release_user_table(uint64_t entry) {
    if ((entry & VMM_PRESENT) == 0) {
        return;
    }
    pmm_free_frame(entry & ENTRY_ADDRESS_MASK);
    if (user_frames != 0) {
        user_frames--;
    }
    if (user_tables != 0) {
        user_tables--;
    }
}

/* Pointer to the leaf entry covering `virtual` in `space`, or NULL. */
static uint64_t *space_leaf_slot(uint64_t space, uint64_t virtual) {
    if (space == 0 || virtual >= USER_SPACE_LIMIT) {
        return NULL;
    }

    uint64_t entry = space_root(space)[(virtual >> 39) & 0x1FF];
    if ((entry & VMM_PRESENT) == 0 || (entry & VMM_HUGE) != 0) {
        return NULL;
    }
    uint64_t *pdpt = (uint64_t *)((entry & ENTRY_ADDRESS_MASK) + hhdm_base);

    entry = pdpt[(virtual >> 30) & 0x1FF];
    if ((entry & VMM_PRESENT) == 0 || (entry & VMM_HUGE) != 0) {
        return NULL;
    }
    uint64_t *pd = (uint64_t *)((entry & ENTRY_ADDRESS_MASK) + hhdm_base);

    entry = pd[(virtual >> 21) & 0x1FF];
    if ((entry & VMM_PRESENT) == 0 || (entry & VMM_HUGE) != 0) {
        return NULL;
    }
    uint64_t *pt = (uint64_t *)((entry & ENTRY_ADDRESS_MASK) + hhdm_base);

    return &pt[(virtual >> 12) & 0x1FF];
}

void vmm_space_destroy(uint64_t space) {
    if (space == 0) {
        return;
    }

    /*
     * Never free the tables the CPU is running on. The normal path switches to
     * the kernel space first, but a caller that forgot would resume on freed
     * memory and triple-fault; the kernel half is shared by every space, so
     * falling back here costs nothing and cannot lose anything.
     */
    if (space == vmm_current_space()) {
        vmm_switch_space(0);
    }

    uint64_t *root = space_root(space);

    /* The upper half is the kernel's and is never freed here. */
    for (uint64_t i = 0; i < ENTRIES_PER_TABLE / 2; i++) {
        uint64_t entry = root[i];
        if ((entry & VMM_PRESENT) == 0) {
            continue;
        }
        uint64_t *pdpt = (uint64_t *)((entry & ENTRY_ADDRESS_MASK) + hhdm_base);

        for (uint64_t j = 0; j < ENTRIES_PER_TABLE; j++) {
            uint64_t pdpt_entry = pdpt[j];
            if ((pdpt_entry & VMM_PRESENT) == 0) {
                continue;
            }
            if ((pdpt_entry & VMM_HUGE) != 0) { /* 1 GiB leaf */
                release_user_frame(pdpt_entry);
                continue;
            }
            uint64_t *pd = (uint64_t *)((pdpt_entry & ENTRY_ADDRESS_MASK) + hhdm_base);

            for (uint64_t k = 0; k < ENTRIES_PER_TABLE; k++) {
                uint64_t pd_entry = pd[k];
                if ((pd_entry & VMM_PRESENT) == 0) {
                    continue;
                }
                if ((pd_entry & VMM_HUGE) != 0) { /* 2 MiB leaf */
                    release_user_frame(pd_entry);
                    continue;
                }
                uint64_t *pt = (uint64_t *)((pd_entry & ENTRY_ADDRESS_MASK) + hhdm_base);

                for (uint64_t l = 0; l < ENTRIES_PER_TABLE; l++) {
                    release_user_frame(pt[l]);
                }
                release_user_table(pd_entry);
            }
            release_user_table(pdpt_entry);
        }
        release_user_table(entry);
    }

    /* The PML4 address itself carries no flags; mark it present so the
     * shared release helper sees a frame. It is a page-table frame, not a
     * leaf, so the table counter moves too. */
    release_user_table(space | VMM_PRESENT);

    if (user_spaces != 0) {
        user_spaces--;
    }
}

uint64_t vmm_user_space_count(void) {
    return user_spaces;
}

uint64_t vmm_user_frame_count(void) {
    return user_frames;
}

uint64_t vmm_user_table_count(void) {
    return user_tables;
}
