/*
 * EchOS — ELF64 loader tests.
 *
 * These build ELF images in kernel memory, one byte at a time, and check what
 * the loader says about each of them. That is the only way to cover the cases
 * a hand-written file cannot: integer overflow at the top of the address
 * space, a segment claiming bytes outside the file, two segments sharing one
 * page, a permission union that would be writable and executable, and a
 * read failure halfway through a load that has already mapped frames.
 *
 * Every test that touches an address space checks that the space and its frames
 * are back at the baseline afterwards: the loader's contract is that the caller's
 * vmm_space_destroy() cleans up completely, and this is where that is proved.
 */

#include <echos/elf.h>
#include <echos/vmm.h>
#include <echos/pmm.h>
#include <echos/panic.h>
#include <echos/kprintf.h>
#include <echos/abi.h>
#include <echos/types.h>

#define PAGE VMM_PAGE_SIZE
#define IMAGE_MAX 1024 /* room for a 512-byte image plus a moved phdr table */

struct test_header {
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

struct test_phdr {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t vaddr;
    uint64_t paddr;
    uint64_t filesz;
    uint64_t memsz;
    uint64_t align;
} __attribute__((packed));

_Static_assert(sizeof(struct test_header) == 64, "test header is 64 bytes");
_Static_assert(sizeof(struct test_phdr) == 56, "test phdr is 56 bytes");

static uint8_t image[IMAGE_MAX];
static uint64_t image_size;
static uint64_t invalid_cases;
static uint64_t valid_cases;

static struct test_header *header(void) {
    return (struct test_header *)image;
}

static struct test_phdr *phdr(uint64_t index) {
    return (struct test_phdr *)(image + 64 + index * ELF_PROGRAM_HEADER_SIZE);
}

static void clear_image(uint64_t size) {
    image_size = size;
    for (uint64_t i = 0; i < IMAGE_MAX; i++) {
        image[i] = 0;
    }
}

/*
 * The reference image: two segments, headers inside the first one.
 *
 *   seg0  file 0x000..0x120 -> 0x400000..0x400120  R + X
 *   seg1  file 0x120..0x130 -> 0x401120..0x401138  R + W (8 bytes of BSS)
 *   entry 0x400080, inside seg0's file-backed part
 */
static void build_valid(void) {
    clear_image(0x130);

    struct test_header *h = header();
    h->ident[0] = ELF_MAGIC_0;
    h->ident[1] = ELF_MAGIC_1;
    h->ident[2] = ELF_MAGIC_2;
    h->ident[3] = ELF_MAGIC_3;
    h->ident[4] = ELF_CLASS_64;
    h->ident[5] = ELF_DATA_LSB;
    h->ident[6] = ELF_VERSION_CURRENT;
    h->ident[7] = ELF_OSABI_SYSV;
    h->type = ELF_TYPE_EXEC;
    h->machine = ELF_MACHINE_X86_64;
    h->version = ELF_VERSION_CURRENT;
    h->entry = 0x400080;
    h->phoff = 64;
    h->ehsize = ELF_HEADER_SIZE;
    h->phentsize = ELF_PROGRAM_HEADER_SIZE;
    h->phnum = 2;

    struct test_phdr *code = phdr(0);
    code->type = ELF_PT_LOAD;
    code->flags = ELF_PF_R | ELF_PF_X;
    code->offset = 0;
    code->vaddr = ELF_LOAD_MIN;
    code->filesz = 0x120;
    code->memsz = 0x120;
    code->align = PAGE;

    struct test_phdr *data = phdr(1);
    data->type = ELF_PT_LOAD;
    data->flags = ELF_PF_R | ELF_PF_W;
    data->offset = 0x120;
    data->vaddr = 0x401120; /* deliberately not page aligned */
    data->filesz = 0x10;
    data->memsz = 0x18;
    data->align = PAGE;

    for (uint64_t i = 0x120; i < 0x130; i++) {
        image[i] = (uint8_t)(0x5A + (i - 0x120));
    }
}

static void load_source(struct elf_source *source,
                        struct elf_memory_source *memory) {
    elf_memory_source_init(source, memory, image, image_size);
}

/* Validate whatever is in `image` and require the documented status. */
static void expect_status(const char *what, enum elf_status expected) {
    struct elf_source source;
    struct elf_memory_source memory;
    load_source(&source, &memory);

    struct elf_image parsed;
    enum elf_status got = elf_validate(&source, &parsed);
    invalid_cases++;
    if (got != expected) {
        kprintf("ELF test    : %s returned \"%s\", expected \"%s\"\n", what,
                elf_status_name(got), elf_status_name(expected));
        panic("ELF validation test failed");
    }
}

static uint8_t *physical(uint64_t space, uint64_t virtual) {
    uint64_t frame = vmm_space_translate(space, virtual);
    if (frame == 0) {
        panic("ELF test: expected a mapping and found none");
    }
    return (uint8_t *)vmm_phys_to_virt(frame & ~(PAGE - 1)) +
           (virtual & (PAGE - 1));
}

static void check(bool condition, const char *what) {
    if (!condition) {
        kprintf("ELF test    : %s\n", what);
        panic("ELF loader test failed");
    }
}

/* All ELF metadata rejections, each with the status the loader promises. */
static void validation_tests(void) {
    build_valid();

    /* The reference image is valid: if this ever fails, the rest is noise. */
    {
        struct elf_source source;
        struct elf_memory_source memory;
        load_source(&source, &memory);
        struct elf_image parsed;
        check(elf_validate(&source, &parsed) == ELF_OK,
              "the reference image does not validate");
        check(parsed.entry == 0x400080, "the entry point was not reported");
        check(parsed.segments == 2, "the segment count is wrong");
        check(parsed.pages == 2, "the planned page count is wrong");
    }

    build_valid();
    image_size = 32;
    expect_status("truncated header", ELF_ERR_TRUNCATED);

    build_valid();
    image[1] = 'X';
    expect_status("bad magic", ELF_ERR_MAGIC);

    build_valid();
    header()->ident[4] = 1;
    expect_status("ELF32 class", ELF_ERR_CLASS);

    build_valid();
    header()->ident[5] = 2;
    expect_status("big-endian", ELF_ERR_DATA);

    build_valid();
    header()->ident[6] = 0;
    expect_status("bad ident version", ELF_ERR_IDENT_VERSION);

    build_valid();
    header()->ident[7] = 9;
    expect_status("unknown OS ABI", ELF_ERR_OSABI);

    build_valid();
    header()->version = 0;
    expect_status("bad e_version", ELF_ERR_VERSION);

    build_valid();
    header()->machine = 3; /* EM_386 */
    expect_status("wrong architecture", ELF_ERR_MACHINE);

    build_valid();
    header()->type = 3; /* ET_DYN */
    expect_status("unsupported ELF type", ELF_ERR_TYPE);

    build_valid();
    header()->ehsize = 52;
    expect_status("small header size", ELF_ERR_HEADER_SIZE);

    build_valid();
    header()->phentsize = 32;
    expect_status("small program header size", ELF_ERR_PHENT_SIZE);

    build_valid();
    header()->phnum = 0;
    expect_status("no program headers", ELF_ERR_PHDR_COUNT);

    build_valid();
    header()->phnum = 200;
    expect_status("too many program headers", ELF_ERR_PHDR_COUNT);

    build_valid();
    header()->phoff = 0x100000;
    expect_status("program headers beyond the file", ELF_ERR_PHDR_RANGE);

    build_valid();
    header()->phnum = 3; /* 0x40 + 3 * 56 = 0xE8 -> inside; shrink instead */
    image_size = 0x80;
    expect_status("program header table overruns the file", ELF_ERR_PHDR_RANGE);

    build_valid();
    phdr(0)->type = 4; /* PT_NOTE */
    phdr(1)->type = 4;
    expect_status("no PT_LOAD", ELF_ERR_NO_SEGMENTS);

    build_valid();
    phdr(0)->type = ELF_PT_INTERP;
    expect_status("dynamic executable", ELF_ERR_DYNAMIC);

    build_valid();
    phdr(0)->type = ELF_PT_DYNAMIC;
    expect_status("PT_DYNAMIC", ELF_ERR_DYNAMIC);

    build_valid();
    phdr(0)->memsz = 0;
    expect_status("zero segment size", ELF_ERR_SEGMENT_SIZE);

    build_valid();
    phdr(0)->filesz = 0x140;
    phdr(0)->memsz = 0x100;
    expect_status("file larger than memory", ELF_ERR_SEGMENT_SIZE);

    build_valid();
    phdr(0)->filesz = 0x1000;
    phdr(0)->memsz = 0x1000;
    expect_status("segment beyond the file", ELF_ERR_SEGMENT_RANGE);

    build_valid();
    phdr(0)->flags = ELF_PF_R | ELF_PF_X | 0x10;
    expect_status("unknown segment flags", ELF_ERR_FLAGS);

    build_valid();
    phdr(0)->flags = ELF_PF_W | ELF_PF_X;
    expect_status("writable and executable segment", ELF_ERR_WX);

    build_valid();
    phdr(0)->align = 3;
    expect_status("alignment not a power of two", ELF_ERR_ALIGN);

    build_valid();
    phdr(0)->vaddr = 0x400010;
    phdr(0)->offset = 0x40; /* both inside the file, but 0xFD0 apart mod 4K */
    phdr(0)->filesz = 0x80;
    phdr(0)->memsz = 0x80;
    expect_status("vaddr and offset not congruent", ELF_ERR_ALIGN);

    build_valid();
    phdr(0)->align = 0;
    phdr(0)->vaddr = 0x1000;
    expect_status("segment below the program window", ELF_ERR_ADDRESS);

    build_valid();
    phdr(1)->align = 0;
    phdr(1)->vaddr = ELF_LOAD_MAX;
    phdr(1)->memsz = 0x1000;
    expect_status("segment above the program window", ELF_ERR_ADDRESS);

    build_valid();
    phdr(0)->align = 0;
    phdr(0)->vaddr = 0xFFFFFFFFFFFFF000ULL;
    phdr(0)->memsz = 0x2000;
    expect_status("vaddr + memsz overflow", ELF_ERR_OVERFLOW);

    build_valid();
    phdr(1)->align = 0;
    phdr(1)->vaddr = 0x400100; /* inside seg0 */
    expect_status("overlapping segments", ELF_ERR_OVERLAP);

    build_valid();
    header()->entry = 0x400200; /* past the end of seg0's file data */
    expect_status("entry point outside every segment", ELF_ERR_ENTRY);

    build_valid();
    header()->entry = 0x401130; /* in seg1's BSS, so a jump into zeroes */
    expect_status("entry point in a BSS region", ELF_ERR_ENTRY);

    build_valid();
    {
        struct elf_source source;
        struct elf_memory_source memory;
        elf_memory_source_init(&source, &memory, image, image_size);
        source.size = ELF_MAX_FILE_SIZE + 1;
        struct elf_image parsed;
        invalid_cases++;
        if (elf_validate(&source, &parsed) != ELF_ERR_TOO_LARGE) {
            panic("ELF test: an oversized file was not refused");
        }
    }

}

/* A source that stops answering after a fixed number of reads. */
struct failing_source {
    const uint8_t *data;
    uint64_t size;
    uint64_t budget;
};

static bool failing_read(void *context, uint64_t offset, void *buffer,
                         uint64_t length) {
    struct failing_source *failing = context;
    if (failing->budget == 0) {
        return false; /* simulate the disk going away mid-load */
    }
    failing->budget--;
    if (offset > failing->size || length > failing->size - offset) {
        return false;
    }
    const uint8_t *source = failing->data + offset;
    uint8_t *target = buffer;
    for (uint64_t i = 0; i < length; i++) {
        target[i] = source[i];
    }
    return true;
}

/* Loading into a real address space: layout, contents, permissions, cleanup. */
static void load_tests(void) {
    uint64_t spaces_baseline = vmm_user_space_count();
    uint64_t frames_baseline = vmm_user_frame_count();

    build_valid();
    struct elf_source source;
    struct elf_memory_source memory;
    load_source(&source, &memory);

    uint64_t space = vmm_create_space();
    check(space != 0, "could not create a test address space");

    struct elf_image loaded;
    check(elf_load(space, &source, &loaded) == ELF_OK,
          "the reference image did not load");
    valid_cases++;

    check(loaded.entry == 0x400080, "loaded entry point is wrong");
    check(loaded.pages == 2, "loaded page count is wrong");
    check(loaded.phdr_address == 0x400040,
          "AT_PHDR was not located inside the first segment");
    check(loaded.phdr_count == 2 && loaded.phdr_size == 56,
          "AT_PHNUM/AT_PHENT are wrong");

    check(physical(space, ELF_LOAD_MIN)[0] == ELF_MAGIC_0,
          "the file bytes did not land at the segment address");
    check(physical(space, 0x401120)[0] == 0x5A,
          "the second segment's file bytes are wrong");
    for (uint64_t i = 0; i < 8; i++) {
        check(physical(space, 0x401130 + i)[0] == 0,
              "the BSS bytes were not zeroed");
    }

    /*
     * Permissions: the code page is executable and not writable, the data page
     * is writable and non-executable. NX is only asserted when the CPU has it.
     */
    uint64_t code_flags = vmm_space_page_flags(space, ELF_LOAD_MIN);
    uint64_t data_flags = vmm_space_page_flags(space, 0x401000);
    check((code_flags & (VMM_PRESENT | VMM_USER)) ==
              (VMM_PRESENT | VMM_USER),
          "the code page is not user accessible");
    check((code_flags & VMM_WRITABLE) == 0, "the code page is writable");
    check((code_flags & VMM_NO_EXECUTE) == 0, "the code page is not executable");
    check((data_flags & VMM_WRITABLE) != 0, "the data page is not writable");
    if (vmm_nx_enabled()) {
        check((data_flags & VMM_NO_EXECUTE) != 0, "the data page is executable");
    }

    vmm_space_destroy(space);
    check(vmm_user_space_count() == spaces_baseline,
          "loading left an address space behind");
    check(vmm_user_frame_count() == frames_baseline,
          "loading left frames behind");

    /* A shared page between two read-execute segments is allowed. */
    {
        clear_image(0x300);
        struct test_header *h = header();
        h->ident[0] = ELF_MAGIC_0;
        h->ident[1] = ELF_MAGIC_1;
        h->ident[2] = ELF_MAGIC_2;
        h->ident[3] = ELF_MAGIC_3;
        h->ident[4] = ELF_CLASS_64;
        h->ident[5] = ELF_DATA_LSB;
        h->ident[6] = ELF_VERSION_CURRENT;
        h->type = ELF_TYPE_EXEC;
        h->machine = ELF_MACHINE_X86_64;
        h->version = ELF_VERSION_CURRENT;
        h->entry = ELF_LOAD_MIN + 0x10;
        h->phoff = 64;
        h->ehsize = ELF_HEADER_SIZE;
        h->phentsize = ELF_PROGRAM_HEADER_SIZE;
        h->phnum = 2;

        struct test_phdr *first = phdr(0);
        first->type = ELF_PT_LOAD;
        first->flags = ELF_PF_R | ELF_PF_X;
        first->offset = 0; /* covers the headers */
        first->vaddr = ELF_LOAD_MIN;
        first->filesz = 0x40;
        first->memsz = 0x40;
        first->align = 0;

        struct test_phdr *second = phdr(1);
        second->type = ELF_PT_LOAD;
        second->flags = ELF_PF_R | ELF_PF_X;
        second->offset = 0x200;
        second->vaddr = ELF_LOAD_MIN + 0x800; /* same page as `first` */
        second->filesz = 0x40;
        second->memsz = 0x40;
        second->align = 0;
        image[0x200] = 0x77;

        struct elf_source shared_source;
        struct elf_memory_source shared_memory;
        elf_memory_source_init(&shared_source, &shared_memory, image,
                               image_size);

        space = vmm_create_space();
        struct elf_image shared_image;
        check(elf_load(space, &shared_source, &shared_image) == ELF_OK,
              "two segments sharing a page did not load");
        valid_cases++;
        check(shared_image.pages == 1,
              "a page shared by two segments was mapped twice");
        check(physical(space, ELF_LOAD_MIN)[0] == ELF_MAGIC_0,
              "the first segment's bytes are missing from the shared page");
        check(physical(space, ELF_LOAD_MIN + 0x800)[0] == 0x77,
              "the second segment's bytes are missing from the shared page");
        vmm_space_destroy(space);
        check(vmm_user_frame_count() == frames_baseline,
              "the shared-page load leaked frames");

        /* The same shape with a writable segment: the union would be W+X. */
        second->flags = ELF_PF_R | ELF_PF_W;
        space = vmm_create_space();
        check(elf_load(space, &shared_source, &shared_image) == ELF_ERR_WX,
              "a writable+executable permission union was accepted");
        vmm_space_destroy(space);
        check(vmm_user_frame_count() == frames_baseline,
              "the refused shared-page load leaked frames");
    }

    /* A read failure after the frames are mapped must leave nothing behind. */
    {
        build_valid();
        struct failing_source failing = {
            .data = image,
            .size = image_size,
            .budget = 4, /* header, two phdrs, the re-read; then fail */
        };
        struct elf_source failing_source_view = {
            .context = &failing,
            .read = failing_read,
            .size = image_size,
        };
        space = vmm_create_space();
        struct elf_image partial;
        check(elf_load(space, &failing_source_view, &partial) ==
                  ELF_ERR_SOURCE,
              "a mid-copy read failure was not reported");
        vmm_space_destroy(space);
        check(vmm_user_frame_count() == frames_baseline,
              "a partial load leaked frames");
        check(vmm_user_space_count() == spaces_baseline,
              "a partial load leaked an address space");
    }

    /*
     * The size claims bytes the source cannot deliver: every metadata check
     * passes because the file says it is that long, and the copy is what
     * fails. That is the case a corrupt cluster chain produces, and the loader
     * must report it rather than map a page of stale frame contents.
     */
    {
        build_valid();
        phdr(1)->filesz = 0x200;
        phdr(1)->memsz = 0x200;

        struct elf_source lying;
        struct elf_memory_source real;
        elf_memory_source_init(&lying, &real, image, image_size);
        lying.size = image_size + 0x1000;

        space = vmm_create_space();
        struct elf_image short_read;
        check(elf_load(space, &lying, &short_read) == ELF_ERR_SOURCE,
              "a short read during the copy was not reported");
        vmm_space_destroy(space);
        check(vmm_user_frame_count() == frames_baseline,
              "a short read leaked frames");
    }

    /* The space must be empty: an existing mapping is refused, not reused. */
    {
        build_valid();
        load_source(&source, &memory);
        space = vmm_create_space();
        uint64_t frame = pmm_alloc_frame();
        check(frame != 0, "could not allocate a frame for the conflict test");
        check(vmm_space_map_page(space, ELF_LOAD_MIN, frame, VMM_WRITABLE),
              "could not pre-map a page for the conflict test");
        struct elf_image conflict;
        check(elf_load(space, &source, &conflict) == ELF_ERR_SPACE,
              "loading into a non-empty space was accepted");
        vmm_space_destroy(space);
        check(vmm_user_frame_count() == frames_baseline,
              "the conflict test leaked frames");
    }

    /* A file whose program headers are not inside any segment: no AT_PHDR. */
    {
        build_valid();
        /* Move the table to 0x180, outside every segment's file range. */
        struct test_header *h = header();
        for (uint64_t i = 0; i < 2 * ELF_PROGRAM_HEADER_SIZE; i++) {
            image[0x180 + i] = image[64 + i];
        }
        h->phoff = 0x180;
        image_size = 0x180 + 2 * ELF_PROGRAM_HEADER_SIZE;
        /* The segments no longer need to be congruent with the old offsets. */
        phdr(0)->align = 0;
        phdr(1)->align = 0;

        struct elf_source plain;
        struct elf_memory_source plain_memory;
        elf_memory_source_init(&plain, &plain_memory, image, image_size);
        space = vmm_create_space();
        struct elf_image plain_image;
        check(elf_load(space, &plain, &plain_image) == ELF_OK,
              "an image with unmapped program headers did not load");
        valid_cases++;
        check(plain_image.phdr_address == 0,
              "AT_PHDR was advertised for an unmapped table");
        vmm_space_destroy(space);
        check(vmm_user_frame_count() == frames_baseline,
              "the plain load leaked frames");
    }

    check(vmm_user_space_count() == spaces_baseline,
          "an ELF test leaked an address space");
}

#ifdef ECHOS_FIREFOX_TEST
__asm__(".pushsection .rodata\n"
        "ff_start: .incbin \"build/firefox-test/firefox\"\n"
        "ff_end:\n"
        "ld_start: .incbin \"build/firefox-test/ld.so\"\n"
        "ld_end:\n"
        ".popsection\n");
extern const uint8_t ff_start[], ff_end[], ld_start[], ld_end[];

static void firefox_mapping_test(void) {
    struct elf_source program, linker;
    struct elf_memory_source main_mem, ld_mem;
    elf_memory_source_init(&program, &main_mem, ff_start,
                           (uintptr_t)ff_end - (uintptr_t)ff_start);
    elf_memory_source_init(&linker, &ld_mem, ld_start,
                           (uintptr_t)ld_end - (uintptr_t)ld_start);
    uint64_t frames = vmm_user_frame_count();
    uint64_t spaces = vmm_user_space_count();
    struct elf_image unused;
    check(elf_validate(&program, &unused) == ELF_ERR_TYPE,
          "normal exec accepted a Linux binary");
    struct elf_pair pair;
    uint64_t space = vmm_create_space();
    check(space != 0, "Firefox test space");
    enum elf_status result = elf_map_pair(space, &program, &linker, &pair);
    if (result != ELF_OK) kprintf("Firefox mapping: %s\n", elf_status_name(result));
    check(result == ELF_OK, "Firefox ELF pair");
    check(pair.program.phdr_address && pair.interpreter.phdr_address &&
          pair.program.entry < pair.interpreter_base &&
          pair.interpreter.entry >= pair.interpreter_base,
          "Firefox entry points or program headers");
    kprintf("Firefox mapping: %llu program pages, %llu linker pages\n",
            pair.program.pages, pair.interpreter.pages);
    vmm_space_destroy(space);
    space = vmm_create_space();
    check(space != 0 && elf_map_pair(space, &program, &program, &pair) == ELF_ERR_DYNAMIC,
          "accepted nested interpreter");
    vmm_space_destroy(space);
    check(frames == vmm_user_frame_count() && spaces == vmm_user_space_count(),
          "Firefox mapping leak");
    kprintf("Firefox mapping: PASS (no code executed)\n");
}
#endif

void elf_self_test(void) {
#ifdef ECHOS_FIREFOX_TEST
    firefox_mapping_test();
#endif
    invalid_cases = 0;
    valid_cases = 0;
    validation_tests();
    load_tests();
    kprintf("ELF test    : %llu invalid images rejected, %llu valid images "
            "loaded, page permissions checked\n",
            invalid_cases, valid_cases);
    kprintf("ELF test    : shared pages, W+X unions, partial loads and "
            "non-empty spaces all refused safely\n");
}
