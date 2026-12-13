/* EchOS — ELF64 executable loader */
#ifndef ECHOS_ELF_H
#define ECHOS_ELF_H

#include <echos/types.h>

/*
 * Normal process execution supports:
 *
 *   - ELF64, little-endian, x86_64 (EM_X86_64), ET_EXEC, statically linked
 *   - PT_LOAD segments only; a PT_INTERP or PT_DYNAMIC means the file needs a
 *     dynamic linker that does not exist here, so it is refused instead of
 *     being half-loaded
 *   - 4 KiB pages; program segments must live between ELF_LOAD_MIN and
 *     ELF_LOAD_MAX (see <echos/abi.h>)
 *   - a file-backed entry point (an entry inside a NOBITS region would run
 *     zeroes)
 *
 * Everything an executable says is treated as hostile. The loader validates
 * the whole file before it maps anything: a rejected image leaves no frames,
 * no page tables and no process behind. All arithmetic on file-supplied
 * offsets and sizes is done with explicit overflow checks.
 */

/* ELF identification. */
#define ELF_MAGIC_0 0x7F
#define ELF_MAGIC_1 'E'
#define ELF_MAGIC_2 'L'
#define ELF_MAGIC_3 'F'
#define ELF_CLASS_64 2
#define ELF_DATA_LSB 1
#define ELF_VERSION_CURRENT 1
#define ELF_OSABI_SYSV 0
#define ELF_OSABI_LINUX 3

#define ELF_TYPE_EXEC 2
#define ELF_TYPE_DYN 3
#define ELF_MACHINE_X86_64 62
#define ELF_HEADER_SIZE 64
#define ELF_PROGRAM_HEADER_SIZE 56

#define ELF_PT_LOAD    1
#define ELF_PT_DYNAMIC 2
#define ELF_PT_INTERP  3

#define ELF_PF_X 0x1
#define ELF_PF_W 0x2
#define ELF_PF_R 0x4
#define ELF_PF_ALL (ELF_PF_X | ELF_PF_W | ELF_PF_R)

/* Hard limits, so a hostile header cannot make the loader loop or allocate. */
#define ELF_MAX_PROGRAM_HEADERS 64
#define ELF_MAX_SEGMENTS 16
#define ELF_MAX_IMAGE_PAGES 512          /* 2 MiB of user mappings */
#define ELF_MAX_FILE_SIZE (4ULL * 1024 * 1024)

/* Result of a load attempt. */
enum elf_status {
    ELF_OK = 0,
    ELF_ERR_SOURCE,        /* null source/result, or a read failed        */
    ELF_ERR_TOO_LARGE,     /* file bigger than ELF_MAX_FILE_SIZE          */
    ELF_ERR_TRUNCATED,     /* shorter than an ELF header                  */
    ELF_ERR_MAGIC,         /* not "\x7fELF"                               */
    ELF_ERR_CLASS,         /* not ELFCLASS64                              */
    ELF_ERR_DATA,          /* not little-endian                           */
    ELF_ERR_IDENT_VERSION, /* e_ident[EI_VERSION] not 1                   */
    ELF_ERR_VERSION,       /* e_version not 1                             */
    ELF_ERR_OSABI,         /* neither System V nor GNU/Linux              */
    ELF_ERR_MACHINE,       /* not x86_64                                  */
    ELF_ERR_TYPE,          /* not ET_EXEC                                 */
    ELF_ERR_HEADER_SIZE,   /* e_ehsize not 64                             */
    ELF_ERR_PHENT_SIZE,    /* e_phentsize not 56                          */
    ELF_ERR_PHDR_COUNT,    /* 0, or more than ELF_MAX_PROGRAM_HEADERS     */
    ELF_ERR_PHDR_RANGE,    /* program header table outside the file       */
    ELF_ERR_DYNAMIC,       /* PT_INTERP/PT_DYNAMIC: needs a linker        */
    ELF_ERR_NO_SEGMENTS,   /* no PT_LOAD at all                           */
    ELF_ERR_SEGMENT_SIZE,  /* memsz == 0 with data, or filesz > memsz     */
    ELF_ERR_SEGMENT_RANGE, /* segment bytes outside the file              */
    ELF_ERR_ALIGN,         /* p_align not a power of two, or vaddr/offset
                            * not congruent modulo p_align                */
    ELF_ERR_FLAGS,         /* unknown permission bits                     */
    ELF_ERR_WX,            /* one segment asks for write *and* execute    */
    ELF_ERR_ADDRESS,       /* segment outside the program window          */
    ELF_ERR_OVERFLOW,      /* vaddr + memsz or page rounding wrapped      */
    ELF_ERR_OVERLAP,       /* two segments claim the same bytes           */
    ELF_ERR_TOO_MANY_SEGMENTS,
    ELF_ERR_ENTRY,         /* entry point not inside an executable,
                            * file-backed segment                         */
    ELF_ERR_MEMORY,        /* a frame or page table could not be allocated */
    ELF_ERR_SPACE,         /* the address space already maps a page it
                            * needs (it must be freshly created)          */
};

/*
 * A file the loader reads through. `read` must copy exactly `length` bytes or
 * fail; the loader never asks for a byte outside [0, size).
 */
struct elf_source {
    void *context;
    bool (*read)(void *context, uint64_t offset, void *buffer, uint64_t length);
    uint64_t size;
};

/* What a successful load tells the process builder. */
struct elf_image {
    uint64_t entry;        /* e_entry, verified mapped and executable        */
    uint64_t segments;     /* PT_LOAD segments loaded                        */
    uint64_t pages;        /* 4 KiB pages mapped for the image               */
    uint64_t phdr_address; /* where the phdrs ended up in the space, or 0    */
    uint64_t phdr_count;   /* e_phnum (0 when the phdrs are not mapped)      */
    uint64_t phdr_size;    /* e_phentsize (0 when the phdrs are not mapped)  */
};

/* Mapping only. The caller supplies the Linux x86-64 interpreter, owns
 * the fresh space and must destroy it on any failure. No relocation or
 * transfer of control takes place here. */
struct elf_pair {
    struct elf_image program;
    struct elf_image interpreter;
    uint64_t interpreter_base;
};
enum elf_status elf_map_pair(uint64_t space, const struct elf_source *program,
                             const struct elf_source *interpreter,
                             struct elf_pair *pair);

/*
 * Load `source` into the (freshly created, user-half-empty) address space
 * `space`. On success the image segments are mapped with their own ELF
 * permissions and `image` is filled in. On failure the caller must destroy the
 * space: the loader only ever maps pages into it, so vmm_space_destroy() is a
 * complete cleanup and this function frees nothing itself.
 */
enum elf_status elf_load(uint64_t space, const struct elf_source *source,
                         struct elf_image *image);

/*
 * Validation only: exactly the checks elf_load() performs before it maps a
 * single page. `image` receives the entry point, segment count and the number
 * of pages the image would need; the phdr_* fields stay zero because they
 * describe the finished address space. Used by the loader's own tests.
 */
enum elf_status elf_validate(const struct elf_source *source,
                             struct elf_image *image);

/* Stable name of a status, for the boot log. */
const char *elf_status_name(enum elf_status status);

/*
 * The loader's own tests: every rejected shape, then a valid image mapped into
 * a real address space. Panics on the first failure. Runs from the boot path
 * before any process exists.
 */
void elf_self_test(void);

/*
 * A source over a memory buffer, used by the loader's own validation tests.
 * The buffer is trusted kernel memory; the VFS adapter lives in process.c.
 */
struct elf_memory_source {
    const uint8_t *data;
    uint64_t size;
};

void elf_memory_source_init(struct elf_source *source,
                            struct elf_memory_source *memory,
                            const uint8_t *data, uint64_t size);

#endif /* ECHOS_ELF_H */
