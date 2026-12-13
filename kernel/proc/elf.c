/*
 * EchOS — ELF64 executable loader.
 *
 * The loader is a validator first and a mapper second. Nothing is written to
 * the target address space until the entire file has been checked: magic,
 * class, byte order, version, machine, type, header sizes, the program header
 * table bounds, every PT_LOAD's file range, memory range, alignment and
 * congruence, segment permissions and overlaps, and the entry point. Every
 * value comes from the file, so every addition that could wrap is checked
 * explicitly.
 *
 * Mapping then happens in three passes:
 *
 *   1. refuse the load if any page a segment needs is already mapped -- the
 *      caller must hand over a fresh space, and silently reusing a mapping
 *      would mean writing a hostile file's bytes into somebody else's frame;
 *   2. for every page any segment needs, allocate one frame, map it with the
 *      union of the permissions of the segments that touch it, and zero it
 *      (frames are not handed out zeroed, and BSS lives here);
 *   3. copy each segment's file bytes into those frames through the direct map,
 *      then verify that the entry point really resolves in the new space.
 *
 * Working on pages rather than on segments is what makes two segments sharing
 * one page work: the page exists once, with the permissions both of them need,
 * and each segment's bytes are copied into their own part of it. A union that
 * would be writable *and* executable is refused (ELF_ERR_WX) rather than
 * quietly handing a program a page it could rewrite its own code in.
 *
 * The loader never frees anything itself. It only adds mappings to a fresh
 * space, so the caller's vmm_space_destroy() is a complete cleanup after any
 * failure, including a failure halfway through the copy pass.
 */

#include <echos/elf.h>
#include <echos/abi.h>
#include <echos/types.h>
#include <echos/vmm.h>
#include <echos/pmm.h>

#define PAGE VMM_PAGE_SIZE
#define UINT64_LIMIT 0xFFFFFFFFFFFFFFFFULL

struct elf64_header {
    uint8_t ident[16];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t phoff;
    uint64_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
} __attribute__((packed));

struct elf64_program_header {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t vaddr;
    uint64_t paddr;
    uint64_t filesz;
    uint64_t memsz;
    uint64_t align;
} __attribute__((packed));

_Static_assert(sizeof(struct elf64_header) == ELF_HEADER_SIZE,
               "the ELF64 header is 64 bytes");
_Static_assert(sizeof(struct elf64_program_header) == ELF_PROGRAM_HEADER_SIZE,
               "an ELF64 program header is 56 bytes");

/* One PT_LOAD, reduced to what the mapper needs. */
struct segment {
    uint64_t offset;  /* file offset of the segment contents              */
    uint64_t vaddr;   /* first byte of the segment in this process       */
    uint64_t filesz;  /* bytes that come from the file                   */
    uint64_t memsz;   /* bytes that exist in memory (filesz + BSS)       */
    uint64_t flags;   /* ELF_PF_*                                        */
    uint64_t first_page;
    uint64_t end_page; /* exclusive */
};

static uint64_t page_down(uint64_t address) {
    return address & ~(PAGE - 1);
}

/* Round up to a page, reporting overflow instead of wrapping. */
static bool page_up(uint64_t address, uint64_t *result) {
    if (address > UINT64_LIMIT - (PAGE - 1)) {
        return false;
    }
    *result = (address + PAGE - 1) & ~(PAGE - 1);
    return true;
}

static void zero_frame(uint64_t frame) {
    uint64_t *words = (uint64_t *)vmm_phys_to_virt(frame);
    for (uint64_t i = 0; i < PAGE / sizeof(uint64_t); i++) {
        words[i] = 0;
    }
}

static bool ident_matches(const struct elf64_header *header) {
    return header->ident[0] == ELF_MAGIC_0 && header->ident[1] == ELF_MAGIC_1 &&
           header->ident[2] == ELF_MAGIC_2 && header->ident[3] == ELF_MAGIC_3;
}

/* All the file-level checks that do not need the program headers. */
static enum elf_status validate_header(const struct elf64_header *header,
                                       uint64_t file_size, uint16_t expected_type) {
    if (!ident_matches(header)) {
        return ELF_ERR_MAGIC;
    }
    if (header->ident[4] != ELF_CLASS_64) {
        return ELF_ERR_CLASS;
    }
    if (header->ident[5] != ELF_DATA_LSB) {
        return ELF_ERR_DATA;
    }
    if (header->ident[6] != ELF_VERSION_CURRENT) {
        return ELF_ERR_IDENT_VERSION;
    }
    if (header->ident[7] != ELF_OSABI_SYSV &&
        header->ident[7] != ELF_OSABI_LINUX) {
        return ELF_ERR_OSABI;
    }
    if (header->version != ELF_VERSION_CURRENT) {
        return ELF_ERR_VERSION;
    }
    if (header->machine != ELF_MACHINE_X86_64) {
        return ELF_ERR_MACHINE;
    }
    if (header->type != expected_type) {
        return ELF_ERR_TYPE;
    }
    if (header->ehsize != ELF_HEADER_SIZE) {
        return ELF_ERR_HEADER_SIZE;
    }
    if (header->phentsize != ELF_PROGRAM_HEADER_SIZE) {
        return ELF_ERR_PHENT_SIZE;
    }
    if (header->phnum == 0 || header->phnum > ELF_MAX_PROGRAM_HEADERS) {
        return ELF_ERR_PHDR_COUNT;
    }
    if (header->phoff > file_size) {
        return ELF_ERR_PHDR_RANGE;
    }
    uint64_t table_bytes = (uint64_t)header->phnum * ELF_PROGRAM_HEADER_SIZE;
    if (table_bytes > file_size - header->phoff) {
        return ELF_ERR_PHDR_RANGE;
    }
    return ELF_OK;
}

/* Validate one PT_LOAD and reduce it to a segment record. */
static enum elf_status validate_segment(const struct elf64_program_header *ph,
                                        uint64_t file_size,
                                        struct segment *segment) {
    if (ph->memsz == 0) {
        return ELF_ERR_SEGMENT_SIZE;
    }
    if (ph->filesz > ph->memsz) {
        return ELF_ERR_SEGMENT_SIZE;
    }
    if (ph->filesz != 0) {
        if (ph->offset > file_size || ph->filesz > file_size - ph->offset) {
            return ELF_ERR_SEGMENT_RANGE;
        }
    }
    if ((ph->flags & ~ELF_PF_ALL) != 0) {
        return ELF_ERR_FLAGS;
    }
    if ((ph->flags & ELF_PF_W) != 0 && (ph->flags & ELF_PF_X) != 0) {
        /* Refused on purpose: no EchOS program needs a page that is both
         * writable and executable, and permitting it would make every other
         * W^X guarantee in this kernel a suggestion. */
        return ELF_ERR_WX;
    }
    if (ph->align > 1) {
        if ((ph->align & (ph->align - 1)) != 0) {
            return ELF_ERR_ALIGN;
        }
        if ((ph->vaddr - ph->offset) % ph->align != 0) {
            return ELF_ERR_ALIGN;
        }
    }

    if (ph->vaddr < ELF_LOAD_MIN) {
        return ELF_ERR_ADDRESS;
    }
    if (ph->vaddr > UINT64_LIMIT - ph->memsz) {
        return ELF_ERR_OVERFLOW;
    }
    uint64_t end = ph->vaddr + ph->memsz;
    if (end > ELF_LOAD_MAX) {
        return ELF_ERR_ADDRESS;
    }

    uint64_t first = page_down(ph->vaddr);
    uint64_t last = 0;
    if (!page_up(end, &last)) {
        return ELF_ERR_OVERFLOW;
    }

    segment->offset = ph->offset;
    segment->vaddr = ph->vaddr;
    segment->filesz = ph->filesz;
    segment->memsz = ph->memsz;
    segment->flags = ph->flags;
    segment->first_page = first;
    segment->end_page = last;
    return ELF_OK;
}

/* Byte-range overlap between two segments, i.e. two claims on one address. */
static bool segments_overlap(const struct segment *left,
                             const struct segment *right) {
    return left->vaddr < right->vaddr + right->memsz &&
           right->vaddr < left->vaddr + left->memsz;
}

/* True when `page` is inside the page range of `segment`. */
static bool segment_covers_page(const struct segment *segment, uint64_t page) {
    return page >= segment->first_page && page < segment->end_page;
}

/*
 * Everything that can be decided without touching an address space: header,
 * program headers, segment records, overlaps, size limits and the entry point.
 * On success `segments` holds `*count_out` records and `image` holds the
 * file-derived facts (its phdr_* fields are zero -- those need the space).
 */
static enum elf_status validate_image(const struct elf_source *source,
                                      struct elf_image *image,
                                      struct segment *segments,
                                      uint64_t *count_out, uint64_t bias,
                                      bool needs_interp) {
    if (source == NULL || source->read == NULL || image == NULL) {
        return ELF_ERR_SOURCE;
    }
    if (source->size > ELF_MAX_FILE_SIZE) {
        return ELF_ERR_TOO_LARGE;
    }
    if (source->size < ELF_HEADER_SIZE) {
        return ELF_ERR_TRUNCATED;
    }

    struct elf64_header header;
    if (!source->read(source->context, 0, &header, sizeof(header))) {
        return ELF_ERR_SOURCE;
    }

    enum elf_status status = validate_header(&header, source->size,
                                             bias ? ELF_TYPE_DYN : ELF_TYPE_EXEC);
    if (status != ELF_OK) {
        return status;
    }

    uint64_t count = 0;
    if (header.entry > UINT64_LIMIT - bias) return ELF_ERR_OVERFLOW;
    header.entry += bias;
    bool found_interp = false;
    bool found_dynamic = false;
    uint64_t total_pages = 0;

    for (uint64_t i = 0; i < header.phnum; i++) {
        struct elf64_program_header ph;
        uint64_t offset = header.phoff + i * ELF_PROGRAM_HEADER_SIZE;
        if (!source->read(source->context, offset, &ph, sizeof(ph))) {
            return ELF_ERR_SOURCE;
        }

        if (ph.type == ELF_PT_INTERP) {
            static const char expected[] = "/lib64/ld-linux-x86-64.so.2";
            char path[sizeof(expected)];
            if (!needs_interp || found_interp || ph.filesz != sizeof(path) ||
                ph.offset > source->size || sizeof(path) > source->size - ph.offset)
                return ELF_ERR_DYNAMIC;
            if (!source->read(source->context, ph.offset, path, sizeof(path)))
                return ELF_ERR_SOURCE;
            for (uint64_t k = 0; k < sizeof(path); k++)
                if (path[k] != expected[k]) return ELF_ERR_DYNAMIC;
            found_interp = true;
        }
        if (ph.type == ELF_PT_DYNAMIC) {
            if (!bias || found_dynamic) return ELF_ERR_DYNAMIC;
            found_dynamic = true;
        }
        if (ph.type != ELF_PT_LOAD) {
            continue; /* notes, stack sizes, TLS: none of them are loadable */
        }
        if (ph.memsz == 0 && ph.filesz == 0) {
            continue; /* an empty PT_LOAD maps nothing */
        }
        if (count == ELF_MAX_SEGMENTS) {
            return ELF_ERR_TOO_MANY_SEGMENTS;
        }

        if (ph.vaddr > UINT64_LIMIT - bias) return ELF_ERR_OVERFLOW;
        if (ph.align > 1 && bias % ph.align) return ELF_ERR_ALIGN;
        ph.vaddr += bias;
        struct segment segment;
        status = validate_segment(&ph, source->size, &segment);
        if (status != ELF_OK) {
            return status;
        }
        for (uint64_t j = 0; j < count; j++) {
            if (segments_overlap(&segments[j], &segment)) {
                return ELF_ERR_OVERLAP;
            }
        }

        uint64_t pages = (segment.end_page - segment.first_page) / PAGE;
        if (pages > ELF_MAX_IMAGE_PAGES - total_pages) {
            return ELF_ERR_TOO_LARGE;
        }
        total_pages += pages;

        segments[count++] = segment;
    }

    if (needs_interp != found_interp || (bias && !found_dynamic))
        return ELF_ERR_DYNAMIC;
    if (count == 0) {
        return ELF_ERR_NO_SEGMENTS;
    }

    /*
     * The entry point must be inside an executable segment *and* inside its
     * file-backed part: an entry in BSS would be a jump into zeroes.
     */
    bool entry_ok = false;
    for (uint64_t s = 0; s < count; s++) {
        const struct segment *segment = &segments[s];
        if ((segment->flags & ELF_PF_X) == 0) {
            continue;
        }
        if (header.entry >= segment->vaddr &&
            header.entry - segment->vaddr < segment->filesz) {
            entry_ok = true;
            break;
        }
    }
    if (!entry_ok) {
        return ELF_ERR_ENTRY;
    }

    /* One page cannot ask to be writable *and* executable through the union
     * of two segments either -- that is the same hole by another route. */
    for (uint64_t s = 0; s < count; s++) {
        for (uint64_t page = segments[s].first_page;
             page < segments[s].end_page; page += PAGE) {
            bool writable = false;
            bool executable = false;
            for (uint64_t t = 0; t < count; t++) {
                if (!segment_covers_page(&segments[t], page)) {
                    continue;
                }
                if ((segments[t].flags & ELF_PF_W) != 0) {
                    writable = true;
                }
                if ((segments[t].flags & ELF_PF_X) != 0) {
                    executable = true;
                }
            }
            if (writable && executable) {
                return ELF_ERR_WX;
            }
        }
    }

    image->entry = header.entry;
    image->segments = count;
    image->pages = total_pages;
    image->phdr_address = 0;
    image->phdr_count = 0;
    image->phdr_size = 0;
    *count_out = count;
    return ELF_OK;
}

/* ------------------------------------------------------------------------- */
/* Mapping                                                                   */
/* ------------------------------------------------------------------------- */

/*
 * A freshly created space has an empty user half, so any mapping the image
 * needs that already exists means the caller reused a space. Refusing is the
 * only safe answer: the alternative is writing file bytes into a frame that
 * something else owns.
 */
static enum elf_status require_empty_pages(uint64_t space,
                                           const struct segment *segments,
                                           uint64_t count) {
    for (uint64_t s = 0; s < count; s++) {
        for (uint64_t page = segments[s].first_page;
             page < segments[s].end_page; page += PAGE) {
            if (vmm_space_translate(space, page) != 0) {
                return ELF_ERR_SPACE;
            }
        }
    }
    return ELF_OK;
}

/* Map, zero and fill the image. Assumes everything has been validated. */
static enum elf_status map_image(uint64_t space, const struct elf_source *source,
                                 const struct segment *segments,
                                 uint64_t segment_count, uint64_t *pages_out) {
    uint64_t pages = 0;

    for (uint64_t s = 0; s < segment_count; s++) {
        const struct segment *segment = &segments[s];
        for (uint64_t page = segment->first_page; page < segment->end_page;
             page += PAGE) {
            if (vmm_space_translate(space, page) != 0) {
                continue; /* an earlier segment already mapped this page */
            }

            /*
             * Union of the permissions of every segment that touches this
             * page. A page is executable if any segment on it is executable,
             * and writable if any segment on it is writable; validate_image()
             * already refused any page where both are true, so this cannot
             * produce a writable executable page.
             */
            bool writable = false;
            bool executable = false;
            for (uint64_t t = 0; t < segment_count; t++) {
                if (!segment_covers_page(&segments[t], page)) {
                    continue;
                }
                if ((segments[t].flags & ELF_PF_W) != 0) {
                    writable = true;
                }
                if ((segments[t].flags & ELF_PF_X) != 0) {
                    executable = true;
                }
            }

            uint64_t flags = 0;
            if (writable) {
                flags |= VMM_WRITABLE;
            }
            if (!executable) {
                flags |= VMM_NO_EXECUTE;
            }

            uint64_t frame = pmm_alloc_frame();
            if (frame == 0) {
                return ELF_ERR_MEMORY;
            }
            if (!vmm_space_map_page(space, page, frame, flags)) {
                pmm_free_frame(frame);
                return ELF_ERR_SPACE;
            }
            zero_frame(frame);
            pages++;
        }
    }

    /*
     * File-backed contents. Each page already exists, so this walks the file
     * range page by page and reads straight into the frame's direct map: no
     * bounce buffer, and the destination cannot be anything but memory this
     * process owns.
     */
    for (uint64_t s = 0; s < segment_count; s++) {
        const struct segment *segment = &segments[s];
        uint64_t done = 0;
        while (done < segment->filesz) {
            uint64_t address = segment->vaddr + done;
            uint64_t page = page_down(address);
            uint64_t within = address - page;
            uint64_t chunk = PAGE - within;
            if (chunk > segment->filesz - done) {
                chunk = segment->filesz - done;
            }

            uint64_t frame = vmm_space_translate(space, page);
            if (frame == 0) {
                return ELF_ERR_SPACE; /* cannot happen after the mapping pass */
            }
            uint8_t *target = (uint8_t *)vmm_phys_to_virt(page_down(frame)) +
                              within;
            if (!source->read(source->context, segment->offset + done, target,
                              chunk)) {
                return ELF_ERR_SOURCE;
            }
            done += chunk;
        }
    }

    *pages_out = pages;
    return ELF_OK;
}

/*
 * Where the program header table lives in the new space, if anywhere. It is
 * only advertised when it is really inside a loaded segment *and* every page
 * of it is user-readable there, so a program that trusts AT_PHDR can never be
 * pointed at unmapped memory.
 */
static void locate_program_headers(uint64_t space,
                                   const struct elf64_header *header,
                                   const struct segment *segments,
                                   uint64_t segment_count,
                                   struct elf_image *image) {
    uint64_t table_bytes = (uint64_t)header->phnum * ELF_PROGRAM_HEADER_SIZE;

    for (uint64_t s = 0; s < segment_count; s++) {
        const struct segment *segment = &segments[s];
        if (header->phoff < segment->offset) {
            continue;
        }
        uint64_t delta = header->phoff - segment->offset;
        if (delta >= segment->filesz || table_bytes > segment->filesz - delta) {
            continue; /* this segment does not hold the table */
        }
        uint64_t address = segment->vaddr + delta;
        if (!vmm_space_user_range(space, address, table_bytes)) {
            return; /* mapped, but not readable from ring 3 */
        }
        image->phdr_address = address;
        image->phdr_count = header->phnum;
        image->phdr_size = ELF_PROGRAM_HEADER_SIZE;
        return;
    }
}

enum elf_status elf_validate(const struct elf_source *source,
                             struct elf_image *image) {
    struct segment segments[ELF_MAX_SEGMENTS];
    uint64_t count = 0;
    return validate_image(source, image, segments, &count, 0, false);
}

static enum elf_status map_object(uint64_t space, const struct elf_source *source,
                                  struct elf_image *image, uint64_t bias,
                                  bool needs_interp) {
    if (space == 0) {
        return ELF_ERR_SOURCE;
    }

    struct segment segments[ELF_MAX_SEGMENTS];
    uint64_t count = 0;
    enum elf_status status = validate_image(source, image, segments, &count, bias, needs_interp);
    if (status != ELF_OK) {
        return status;
    }

    status = require_empty_pages(space, segments, count);
    if (status != ELF_OK) {
        return status;
    }

    uint64_t pages_mapped = 0;
    status = map_image(space, source, segments, count, &pages_mapped);
    if (status != ELF_OK) {
        return status;
    }

    /* The mapping pass is where a bad address would finally show up. */
    if (vmm_space_translate(space, image->entry) == 0) {
        return ELF_ERR_ENTRY;
    }

    /* Re-read the header for the phdr location; the table is 64 bytes. */
    struct elf64_header header;
    if (!source->read(source->context, 0, &header, sizeof(header))) {
        return ELF_ERR_SOURCE;
    }
    locate_program_headers(space, &header, segments, count, image);

    image->pages = pages_mapped;
    return ELF_OK;
}

enum elf_status elf_load(uint64_t space, const struct elf_source *source,
                         struct elf_image *image) {
    return map_object(space, source, image, 0, false);
}

enum elf_status elf_map_pair(uint64_t space, const struct elf_source *program,
                             const struct elf_source *interpreter,
                             struct elf_pair *pair) {
    if (!pair || !interpreter) return ELF_ERR_SOURCE;
    struct elf_pair result = {.interpreter_base = 0x30000000ULL};
    enum elf_status status = map_object(space, program, &result.program,
                                        ELF_LOAD_MIN, true);
    if (status != ELF_OK) return status;
    if (!result.program.phdr_address) return ELF_ERR_PHDR_RANGE;
    status = map_object(space, interpreter, &result.interpreter,
                        result.interpreter_base, false);
    if (status == ELF_OK) *pair = result;
    return status;
}


/* ------------------------------------------------------------------------- */
/* Memory-backed source (loader tests)                                       */
/* ------------------------------------------------------------------------- */

static bool memory_read(void *context, uint64_t offset, void *buffer,
                        uint64_t length) {
    struct elf_memory_source *memory = context;
    if (memory == NULL || memory->data == NULL) {
        return false;
    }
    if (offset > memory->size || length > memory->size - offset) {
        return false;
    }
    const uint8_t *source = memory->data + offset;
    uint8_t *target = buffer;
    for (uint64_t i = 0; i < length; i++) {
        target[i] = source[i];
    }
    return true;
}

void elf_memory_source_init(struct elf_source *source,
                            struct elf_memory_source *memory,
                            const uint8_t *data, uint64_t size) {
    memory->data = data;
    memory->size = size;
    source->context = memory;
    source->read = memory_read;
    source->size = size;
}

const char *elf_status_name(enum elf_status status) {
    switch (status) {
        case ELF_OK: return "ok";
        case ELF_ERR_SOURCE: return "unreadable source";
        case ELF_ERR_TOO_LARGE: return "file too large";
        case ELF_ERR_TRUNCATED: return "truncated header";
        case ELF_ERR_MAGIC: return "bad magic";
        case ELF_ERR_CLASS: return "not ELF64";
        case ELF_ERR_DATA: return "not little-endian";
        case ELF_ERR_IDENT_VERSION: return "bad e_ident version";
        case ELF_ERR_VERSION: return "bad e_version";
        case ELF_ERR_OSABI: return "unsupported OS ABI";
        case ELF_ERR_MACHINE: return "wrong machine";
        case ELF_ERR_TYPE: return "unexpected ELF type";
        case ELF_ERR_HEADER_SIZE: return "bad header size";
        case ELF_ERR_PHENT_SIZE: return "bad program header size";
        case ELF_ERR_PHDR_COUNT: return "bad program header count";
        case ELF_ERR_PHDR_RANGE: return "program headers outside the file";
        case ELF_ERR_DYNAMIC: return "needs a dynamic linker";
        case ELF_ERR_NO_SEGMENTS: return "no loadable segments";
        case ELF_ERR_SEGMENT_SIZE: return "bad segment sizes";
        case ELF_ERR_SEGMENT_RANGE: return "segment outside the file";
        case ELF_ERR_ALIGN: return "bad segment alignment";
        case ELF_ERR_FLAGS: return "unknown segment flags";
        case ELF_ERR_WX: return "writable and executable segment";
        case ELF_ERR_ADDRESS: return "segment outside the program window";
        case ELF_ERR_OVERFLOW: return "address arithmetic overflow";
        case ELF_ERR_OVERLAP: return "overlapping segments";
        case ELF_ERR_TOO_MANY_SEGMENTS: return "too many segments";
        case ELF_ERR_ENTRY: return "bad entry point";
        case ELF_ERR_MEMORY: return "out of physical memory";
        case ELF_ERR_SPACE: return "address space conflict";
        default: return "unknown";
    }
}
