/*
 * MMAPTEST.ELF — the Milestone 11 user memory interface.
 *
 * Exercises the whole path from ring 3: lazy anonymous mappings, demand-paged
 * zero pages, permission changes, copy-on-write across fork, unmap (whole and
 * partial), and the error cases that must be refused rather than approximated.
 *
 * Several checks are only meaningful from the kernel side (frames really are
 * shared, really are released), so those are asserted by the boot test around
 * this program: it reports its own counters and exits non-zero on any failure.
 *
 * The two contained faults below are deliberate: a write to a read-only page
 * that is not copy-on-write, and a write to an address no mapping covers. Both
 * children must be killed by the kernel with PROCESS_STATUS_FAULTED, while this
 * process keeps running -- that containment is the point, not a side effect.
 */
#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define PAGE 4096ULL
#define PAGES 8ULL
#define REGION (PAGE * PAGES)

static int fail(const char *message) {
    printf("MMAPTEST: FAILED - %s\n", message);
    return 1;
}

/*
 * user_frames counts every frame a user space owns, including page-table
 * frames; a mapping at a fresh PML4 index needs three tables before its first
 * leaf page exists. The demand-paging checks are about leaf pages, so they
 * subtract the tables the kernel reports.
 */
static uint64_t leaf_frames(const struct echos_memstats *stats) {
    return stats->user_frames - stats->user_tables;
}

static int expect_error(void *result, int wanted, const char *what) {
    if (result != MAP_FAILED) {
        printf("MMAPTEST: FAILED - %s was accepted\n", what);
        return 1;
    }
    if (errno != wanted) {
        printf("MMAPTEST: FAILED - %s gave errno %d, wanted %d\n", what, errno,
               wanted);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    printf("MMAPTEST: start pid %u\n", (unsigned)getpid());

    /* ---- the interface refuses what it cannot honour --------------------- */

    if (expect_error(mmap(NULL, 0, ECHOS_PROT_READ | ECHOS_PROT_WRITE,
                          ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS),
                     EINVAL, "a zero-length mapping")) {
        return 1;
    }
    if (expect_error(mmap((void *)0x1234, PAGE,
                          ECHOS_PROT_READ | ECHOS_PROT_WRITE,
                          ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS),
                     EINVAL, "an unaligned hint")) {
        return 1;
    }
    if (expect_error(mmap(NULL, PAGE, ECHOS_PROT_READ, ECHOS_MAP_PRIVATE),
                     EINVAL, "a mapping without MAP_ANONYMOUS")) {
        return 1;
    }
    if (expect_error(mmap(NULL, PAGE, ECHOS_PROT_READ,
                          ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS | 0x01),
                     ENOTSUP, "a shared mapping")) {
        return 1;
    }
    if (expect_error(mmap(NULL, PAGE, ECHOS_PROT_READ,
                          ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS |
                              ECHOS_MAP_FIXED),
                     ENOTSUP, "MAP_FIXED")) {
        return 1;
    }
    if (expect_error(mmap(NULL, PAGE, ECHOS_PROT_NONE,
                          ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS),
                     ENOTSUP, "PROT_NONE")) {
        return 1;
    }
    if (munmap((void *)(uintptr_t)0x1234, PAGE) != -1 || errno != EINVAL) {
        return fail("munmap accepted an unaligned address");
    }
    if (mprotect(NULL, PAGE, ECHOS_PROT_READ) != -1 || errno != EINVAL) {
        return fail("mprotect accepted an unmapped range");
    }

    /* ---- lazy mapping: no frame is spent until a page is touched -------- */

    struct echos_memstats before;
    if (memstats(&before) != 0) {
        return fail("memstats failed");
    }

    uint8_t *region = mmap(NULL, REGION, ECHOS_PROT_READ | ECHOS_PROT_WRITE,
                           ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS);
    if (region == MAP_FAILED) {
        return fail("the 32 KiB mapping failed");
    }
    if (((uintptr_t)region & (PAGE - 1)) != 0) {
        return fail("the mapping is not page aligned");
    }

    struct echos_memstats mapped;
    if (memstats(&mapped) != 0) {
        return fail("memstats failed after mmap");
    }
    if (leaf_frames(&mapped) != leaf_frames(&before)) {
        return fail("mmap allocated leaf frames before a page was touched");
    }
    printf("MMAPTEST: lazy mapping %p, ", (void *)region);
    print_uint(PAGES);
    printf(" pages, 0 leaf frames spent\n");

    /* ---- demand paging: touching a page creates exactly one frame ------- */

    for (uint64_t page = 0; page < PAGES; page++) {
        region[page * PAGE] = (uint8_t)(0x5A + page);
        region[page * PAGE + PAGE - 1] = (uint8_t)(0xA5 - page);
    }

    struct echos_memstats touched;
    if (memstats(&touched) != 0) {
        return fail("memstats failed after touching pages");
    }
    uint64_t created = leaf_frames(&touched) - leaf_frames(&before);
    if (created != PAGES) {
        printf("MMAPTEST: FAILED - ");
        print_uint(PAGES);
        printf(" pages created ");
        print_uint(created);
        printf(" leaf frames\n");
        return 1;
    }

    for (uint64_t page = 0; page < PAGES; page++) {
        if (region[page * PAGE] != (uint8_t)(0x5A + page)) {
            return fail("a demand-filled page lost its data");
        }
        if (region[page * PAGE + PAGE - 1] != (uint8_t)(0xA5 - page)) {
            return fail("a demand-filled page lost its tail byte");
        }
    }
    printf("MMAPTEST: demand paging created ");
    print_uint(PAGES);
    printf(" zero-filled leaf frames\n");

    /* ---- fork shares every page until a write privatises it ------------- */

    /*
     * The region is writable here, so fork shares every page read-only plus
     * the copy-on-write marker. A page already made read-only by mprotect
     * would instead be shared without the marker -- a store there is a real
     * violation in either process -- which is why the protection test below
     * comes after this one, not before it.
     */
    int child = fork();
    if (child < 0) {
        return fail("fork failed");
    }
    if (child == 0) {
        if (region[0] != 0x5A) {
            return fail("the child cannot read the shared page");
        }
        /* Downgrading then restoring write permission must not bypass
         * private copy semantics on a page still shared with the parent. */
        if (mprotect(region + PAGE, PAGE, ECHOS_PROT_READ) ||
            mprotect(region + PAGE, PAGE, ECHOS_PROT_READ | ECHOS_PROT_WRITE))
            return fail("could not change protection on a shared private page");
        region[PAGE] = 0xEE;
        region[0] = 0xEE; /* COW: must copy the page, not touch the parent's */
        if (region[0] != 0xEE) {
            return fail("the child's copy-on-write store did not stick");
        }
        return 77;
    }

    uint64_t status = 0;
    if (waitpid(child, &status) != child || status != 77) {
        return fail("the copy-on-write child did not report its status");
    }
    if (region[0] != 0x5A || region[PAGE] != 0x5B) {
        return fail("the child's store was visible in the parent");
    }
    printf("MMAPTEST: fork shared ");
    print_uint(PAGES);
    printf(" pages, child COW store isolated\n");

    /*
     * The parent's pages are now read-only plus COW. mprotect to writable must
     * privatise each page (it is still shared with the child's old space
     * references at this point), not simply set the write bit.
     */
    if (mprotect(region, REGION, ECHOS_PROT_READ | ECHOS_PROT_WRITE) != 0) {
        return fail("mprotect could not restore write access");
    }
    region[0] = 0x11;
    if (region[0] != 0x11) {
        return fail("the parent could not write its own page again");
    }

    /* ---- protection violations are contained ---------------------------- */

    if (mprotect(region, PAGE, ECHOS_PROT_READ) != 0) {
        return fail("mprotect could not protect the first page");
    }
    child = fork();
    if (child < 0) {
        return fail("fork failed for the protection test");
    }
    if (child == 0) {
        region[0] = 0x99; /* read-only and not COW: must fault */
        return fail("a store to a read-only page did not fault");
    }
    status = 0;
    if (waitpid(child, &status) != child ||
        status != (uint64_t)-1) {
        return fail("a store to a read-only page did not kill the child");
    }

    child = fork();
    if (child < 0) {
        return fail("fork failed for the unmapped test");
    }
    if (child == 0) {
        region[REGION + 4 * PAGE] = 0x42; /* beyond the mapping */
        return fail("a store outside every mapping did not fault");
    }
    status = 0;
    if (waitpid(child, &status) != child || status != (uint64_t)-1) {
        return fail("a store outside every mapping did not kill the child");
    }
    printf("MMAPTEST: read-only and unmapped stores each killed one child\n");

    /* ---- unmap releases the frames that exist, and only those ----------- */

    if (mprotect(region, REGION, ECHOS_PROT_READ | ECHOS_PROT_WRITE) != 0) {
        return fail("mprotect could not prepare the unmap");
    }

    struct echos_memstats before_unmap;
    if (memstats(&before_unmap) != 0) {
        return fail("memstats failed before munmap");
    }
    if (munmap(region + PAGE, 2 * PAGE) != 0) {
        return fail("a partial munmap failed");
    }
    struct echos_memstats after_unmap;
    if (memstats(&after_unmap) != 0) {
        return fail("memstats failed after munmap");
    }
    if (leaf_frames(&before_unmap) - leaf_frames(&after_unmap) != 2) {
        return fail("a partial munmap did not release exactly two frames");
    }
    printf("MMAPTEST: partial munmap released 2 of ");
    print_uint(PAGES);
    printf(" leaf frames\n");

    if (mprotect(region + PAGE, PAGE, ECHOS_PROT_READ) != -1 ||
        errno != EINVAL) {
        return fail("mprotect accepted an unmapped hole");
    }

    /* ---- the VMA table has a hard limit, and says so --------------------- */

    void *spray[80];
    uint64_t sprayed = 0;
    for (uint64_t i = 0; i < 80; i++) {
        void *area = mmap(NULL, PAGE, ECHOS_PROT_READ | ECHOS_PROT_WRITE,
                          ECHOS_MAP_PRIVATE | ECHOS_MAP_ANONYMOUS);
        if (area == MAP_FAILED) {
            if (errno != ENOMEM) {
                return fail("exhausting the VMA table gave the wrong errno");
            }
            break;
        }
        spray[sprayed++] = area;
    }
    if (sprayed == 0 || sprayed == 80) {
        return fail("the VMA table never refused an extra mapping");
    }
    for (uint64_t i = 0; i < sprayed; i++) {
        if (munmap(spray[i], PAGE) != 0) {
            return fail("unmapping a sprayed area failed");
        }
    }
    printf("MMAPTEST: VMA limit reached after ");
    print_uint(sprayed);
    printf(" extra mappings, all released\n");

    if (munmap(region, PAGE) != 0 || munmap(region + 3 * PAGE, 5 * PAGE) != 0) {
        return fail("the final unmap failed");
    }

    struct echos_memstats end;
    if (memstats(&end) != 0) {
        return fail("memstats failed at the end");
    }
    if (leaf_frames(&end) != leaf_frames(&before)) {
        return fail("leaf frames outlived their mappings");
    }

    printf("MMAPTEST: all mappings released, ");
    print_uint(leaf_frames(&touched) - leaf_frames(&end));
    printf(" leaf frames back to the allocator\n");
    printf("MMAPTEST: OK\n");
    return 0;
}
