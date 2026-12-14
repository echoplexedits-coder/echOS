/*
 * EchOS — kernel entry (Milestone 7).
 *
 * Responsibilities at this stage:
 *   - validate the Limine base revision
 *   - take the framebuffer, memory map, firmware type and HHDM from Limine
 *   - bring up serial logging and the framebuffer text console
 *   - build the physical frame allocator from the boot memory map and
 *     reserve every Limine structure the kernel keeps reading
 *   - build and activate the kernel's own page tables (VMM)
 *   - bring up the kernel heap, ACPI tables and the PCI bus
 *   - find the AHCI disk, mount its FAT32 volume and verify a file through
 *     the VFS
 *   - install the GDT/TSS and the IDT, remap the PICs, start the PIT
 *   - enable interrupts and confirm that IRQ0 really delivers timer ticks
 *   - start the preemptive scheduler and run kernel threads on it
 *
 * There is still no user mode, syscall interface or input consumer: those
 * arrive in later milestones (see documentation/STATUS.md).
 */

#include <limine.h>

#include <echos/types.h>
#include <echos/io.h>
#include <echos/serial.h>
#include <echos/console.h>
#include <echos/kprintf.h>
#include <echos/panic.h>
#include <echos/gdt.h>
#include <echos/idt.h>
#include <echos/pic.h>
#include <echos/pit.h>
#include <echos/apic.h>
#include <echos/pmm.h>
#include <echos/vmm.h>
#include <echos/bootinfo.h>
#include <echos/heap.h>
#include <echos/acpi.h>
#include <echos/pci.h>
#include <echos/user.h>
#include <echos/gpt.h>
#include <echos/net.h>
#include <echos/ps2.h>
#include <echos/block.h>
#include <echos/thread.h>
#include <echos/scheduler.h>
#include <echos/process.h>
#include <echos/syscall.h>
#include <echos/ahci.h>
#include <echos/fat32.h>
#include <echos/vfs.h>
#include <echos/console_input.h>
#include <echos/tty.h>
#include <echos/pipe.h>
#include <echos/fpu.h>
#include <echos/clock.h>
#include <echos/sync.h>
#include <echos/atomic.h>
#include <echos/desktop.h>
#include <echos/gfxipc.h>
#include <echos/virtio_gpu.h>

#define ECHOS_NAME    "EchOS"
#define ECHOS_VERSION "0.1"

/* Timer demo: wait until this many ticks have been delivered. */
#define TIMER_TEST_TICKS 100
#define TIMER_FREQUENCY  100

/* Pattern written through the VMM self-test mapping. */
#define VMM_TEST_MAGIC 0x4543484f534d344dULL /* "ECHOSM4M" */

/* ------------------------------------------------------------------------- */
/* Limine requests                                                           */
/* ------------------------------------------------------------------------- */

/* Base revision 6 is the current revision of the Limine boot protocol. */
__attribute__((used, section(".limine_requests")))
static volatile uint64_t echos_base_revision[] = LIMINE_BASE_REVISION(6);

__attribute__((used, section(".limine_requests_start")))
static volatile uint64_t limine_requests_start_marker[] = LIMINE_REQUESTS_START_MARKER;

/*
 * The request structures live in kernel/boot/bootinfo.c, which also reserves
 * their responses and strings in the frame allocator. Only the revision
 * markers stay here.
 */

__attribute__((used, section(".limine_requests_end")))
static volatile uint64_t limine_requests_end_marker[] = LIMINE_REQUESTS_END_MARKER;

/* ------------------------------------------------------------------------- */
/* Boot information gathered from Limine                                     */
/* ------------------------------------------------------------------------- */

struct boot_report {
    const char *bootloader_name;
    const char *bootloader_version;
    const char *firmware;
    uint64_t    usable_bytes;
    uint64_t    ram_bytes;
    uint64_t    memmap_entries;
    uint64_t    fb_width;
    uint64_t    fb_height;
    uint64_t    fb_pitch;
    uint64_t    fb_bytes;
    uint64_t    fb_virtual;
    uint64_t    fb_physical;
    uint16_t    fb_bpp;
    uint64_t    hhdm_offset;
    uint64_t    kernel_phys;
    uint64_t    kernel_virt;
};

static struct boot_report report;
static const char *kernel_cmdline;
static struct fat32_volume storage_volume;
static bool storage_mounted;
static bool storage_verified;

extern uint8_t __kernel_end[];

static bool cmdline_contains(const char *needle) {
    if (kernel_cmdline == NULL || needle == NULL) {
        return false;
    }
    for (const char *haystack = kernel_cmdline; *haystack != '\0'; haystack++) {
        const char *h = haystack;
        const char *n = needle;
        while (*h != '\0' && *n != '\0' && *h == *n) {
            h++;
            n++;
        }
        if (*n == '\0') {
            return true;
        }
    }
    return false;
}

static void cpuid(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                             : "a"(leaf), "c"(0));
}

static const char *firmware_name(uint64_t type) {
    switch (type) {
        case LIMINE_FIRMWARE_TYPE_X86BIOS: return "BIOS";
        case LIMINE_FIRMWARE_TYPE_EFI32:   return "UEFI (32-bit)";
        case LIMINE_FIRMWARE_TYPE_EFI64:   return "UEFI (64-bit)";
        default:                           return "unknown";
    }
}

static void gather_boot_report(void) {
    report.bootloader_name    = "Limine";
    report.bootloader_version = "unknown";

    if (bootloader_info_request.response != NULL) {
        const struct limine_bootloader_info_response *info = bootloader_info_request.response;
        if (info->name != NULL) {
            report.bootloader_name = info->name;
        }
        if (info->version != NULL) {
            report.bootloader_version = info->version;
        }
    }

    report.firmware = firmware_name(
        firmware_type_request.response != NULL
            ? firmware_type_request.response->firmware_type
            : (uint64_t)-1);

    if (memmap_request.response != NULL) {
        const struct limine_memmap_response *mm = memmap_request.response;
        for (uint64_t i = 0; i < mm->entry_count; i++) {
            const struct limine_memmap_entry *entry = mm->entries[i];
            if (entry == NULL) {
                continue;
            }
            if (entry->type == LIMINE_MEMMAP_USABLE) {
                report.usable_bytes += entry->length;
                /* Top of usable RAM: the only honest estimate of installed
                 * memory, since reserved entries also cover MMIO apertures
                 * far above the RAM. */
                uint64_t end = entry->base + entry->length;
                if (end > report.ram_bytes) {
                    report.ram_bytes = end;
                }
            }
        }
        report.memmap_entries = mm->entry_count;
    }

    if (hhdm_request.response != NULL) {
        report.hhdm_offset = hhdm_request.response->offset;
    }

    if (cmdline_request.response != NULL) {
        kernel_cmdline = cmdline_request.response->cmdline;
    }

    if (exec_address_request.response != NULL) {
        report.kernel_phys = exec_address_request.response->physical_base;
        report.kernel_virt = exec_address_request.response->virtual_base;
    }

    if (framebuffer_request.response != NULL &&
        framebuffer_request.response->framebuffer_count > 0) {
        const struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];
        if (fb != NULL) {
            report.fb_width   = fb->width;
            report.fb_height  = fb->height;
            report.fb_pitch   = fb->pitch;
            report.fb_bpp     = fb->bpp;
            report.fb_bytes   = fb->pitch * fb->height;
            report.fb_virtual = (uint64_t)fb->address;
            /* Limine hands out framebuffer addresses inside the HHDM. */
            if (report.fb_virtual >= report.hhdm_offset) {
                report.fb_physical = report.fb_virtual - report.hhdm_offset;
            }
        }
    }
}

static void print_banner(void) {
    kprintf("=================================\n");
    kprintf("%s v%s\n", ECHOS_NAME, ECHOS_VERSION);
    kprintf("Bootloader: Limine\n");
    kprintf("Architecture: x86_64\n");
    kprintf("Firmware: Detected\n");
    kprintf("Memory: Detected\n");
    kprintf("Framebuffer: Detected\n\n");
    kprintf("Kernel initialization complete.\n\n");
    kprintf("%s is running.\n", ECHOS_NAME);
}

static void print_boot_report(void) {
    uint32_t a = 0, b = 0, c = 0, d = 0;
    char vendor[13];

    cpuid(0, &a, &b, &c, &d);
    vendor[0]  = (char)(b & 0xFF);
    vendor[1]  = (char)((b >> 8) & 0xFF);
    vendor[2]  = (char)((b >> 16) & 0xFF);
    vendor[3]  = (char)((b >> 24) & 0xFF);
    vendor[4]  = (char)(d & 0xFF);
    vendor[5]  = (char)((d >> 8) & 0xFF);
    vendor[6]  = (char)((d >> 16) & 0xFF);
    vendor[7]  = (char)((d >> 24) & 0xFF);
    vendor[8]  = (char)(c & 0xFF);
    vendor[9]  = (char)((c >> 8) & 0xFF);
    vendor[10] = (char)((c >> 16) & 0xFF);
    vendor[11] = (char)((c >> 24) & 0xFF);
    vendor[12] = '\0';

    kprintf("----- boot report -----\n");
    kprintf("Bootloader  : %s %s\n", report.bootloader_name, report.bootloader_version);
    kprintf("Firmware    : %s\n", report.firmware);
    kprintf("CPU         : %s\n", vendor);
    kprintf("Memory      : %llu MiB usable / %llu MiB RAM"
            " (%llu memory map entries)\n",
            report.usable_bytes / (1024 * 1024),
            (report.ram_bytes + (1 << 20) - 1) >> 20,
            report.memmap_entries);
    kprintf("Framebuffer : %llux%llu %u bpp, %llu KiB\n",
            report.fb_width, report.fb_height, (unsigned)report.fb_bpp,
            report.fb_bytes / 1024);
    kprintf("HHDM offset : %p\n", (void *)report.hhdm_offset);
    kprintf("Kernel      : virtual %p physical %p\n",
            (void *)report.kernel_virt, (void *)report.kernel_phys);
    kprintf("TSS         : RSP0 %p, double-fault IST1 %p\n",
            (void *)tss_kernel_stack(), (void *)tss_double_fault_stack());
    kprintf("Allocator   : %llu frames free of %llu, VMM CR3 %p\n",
            pmm_free_frame_count(), pmm_total_frames(), (void *)vmm_cr3());
    kprintf("Input       : PS/2 keyboard IRQ1, mouse IRQ12, PIC cascade open\n");
    kprintf("Storage/FS  : %s\n",
            !storage_mounted
                ? "no mounted filesystem"
                : (storage_verified
                       ? (storage_volume.writable
                              ? "FAT32 at / (writable), /HELLO.TXT verified"
                              : "FAT32 at / (read-only), /HELLO.TXT verified")
                       : (storage_volume.writable ? "FAT32 at / (writable)"
                                                  : "FAT32 at / (read-only)")));
}

static void storage_self_test(void) {
    struct block_device *disk = block_at(0);
    if (disk == NULL) {
        kprintf("VFS         : no block device attached\n");
        return;
    }

    if (!fat32_mount(&storage_volume, disk)) {
        kprintf("FAT32       : no FAT32 volume on %s\n", disk->name);
        return;
    }
    kprintf("FAT32       : volume %s, %u-byte sectors, %u-byte clusters, "
            "%u clusters\n",
            storage_volume.label[0] != '\0' ? storage_volume.label : "(none)",
            storage_volume.bytes_per_sector, storage_volume.cluster_bytes,
            storage_volume.cluster_count);

    if (!vfs_mount("/", &storage_volume, fat32_vfs_ops())) {
        kprintf("VFS         : could not mount FAT32 at /\n");
        return;
    }
    storage_mounted = true;

    char buffer[128];
    int64_t bytes = vfs_read_file("/HELLO.TXT", buffer, sizeof(buffer));
    static const char expected[] = "EchOS FAT32 read-only test\n";
    uint64_t expected_length = sizeof(expected) - 1;

    if (bytes < 0 || (uint64_t)bytes != expected_length) {
        kprintf("VFS test    : /HELLO.TXT read failed\n");
        return;
    }
    for (uint64_t i = 0; i < expected_length; i++) {
        if (buffer[i] != expected[i]) {
            kprintf("VFS test    : /HELLO.TXT content mismatch\n");
            return;
        }
    }

    storage_verified = true;
    kprintf("VFS test    : /HELLO.TXT %llu bytes, contents match\n",
            (uint64_t)bytes);
}

static void heap_self_test(void) {
    uint64_t free_before = heap_free_bytes();

    uint64_t *a = kmalloc(sizeof(uint64_t));
    uint64_t *b = kmalloc(64);
    uint64_t *c = kmalloc(1000);
    if (a == NULL || b == NULL || c == NULL) {
        panic("heap self-test: allocation failed");
    }
    if ((uint64_t)a % HEAP_ALIGNMENT != 0 || (uint64_t)b % HEAP_ALIGNMENT != 0 ||
        (uint64_t)c % HEAP_ALIGNMENT != 0) {
        panic("heap self-test: allocation is not 16-byte aligned");
    }
    if (a == b || b == c || a == c) {
        panic("heap self-test: allocator returned the same block twice");
    }

    *a = 0x4543484f53484541ULL; /* "ECHOSHEA" */
    for (uint64_t i = 0; i < 64 / sizeof(uint64_t); i++) {
        b[i] = 0xB0B0B0B0B0B0B0B0ULL + i;
    }
    for (uint64_t i = 0; i < 1000; i++) {
        ((uint8_t *)c)[i] = (uint8_t)(i * 7);
    }

    /* Free in a different order; the two smallest blocks must coalesce. */
    kfree(b);
    kfree(a);
    uint64_t *d = kmalloc(80);
    if (d == NULL) {
        panic("heap self-test: could not reuse freed memory");
    }
    if (d != a) {
        panic("heap self-test: freed blocks did not coalesce into the fit");
    }
    *d = 0x4543484f53484544ULL; /* "ECHOSHED" */

    for (uint64_t i = 0; i < 1000; i++) {
        if (((uint8_t *)c)[i] != (uint8_t)(i * 7)) {
            panic("heap self-test: allocation corrupted by a neighbour");
        }
    }

    kfree(d);
    kfree(c);

    if (heap_used_bytes() != 0 || heap_alloc_count() != 0) {
        panic("heap self-test: allocations leaked");
    }
    if (heap_free_bytes() != free_before) {
        panic("heap self-test: free space was not coalesced back");
    }

    kprintf("Heap test   : read back OK, %llu bytes free of %llu mapped\n",
            heap_free_bytes(), heap_mapped_bytes());
}

static void memory_self_test(void) {
    uint64_t frame = pmm_alloc_frame();
    if (frame == 0) {
        panic("PMM self-test: no free frame");
    }
    if (!vmm_map_page(VMM_TEST_BASE, frame, VMM_WRITABLE | VMM_NO_EXECUTE)) {
        panic("VMM self-test: could not map an allocated frame");
    }

    volatile uint64_t *window = (volatile uint64_t *)VMM_TEST_BASE;
    *window = VMM_TEST_MAGIC;
    uint64_t readback = *window;
    uint64_t translated = vmm_virt_to_phys(VMM_TEST_BASE);

    vmm_unmap_page(VMM_TEST_BASE);
    pmm_free_frame(frame);

    if (readback != VMM_TEST_MAGIC || translated != frame) {
        panic("VMM self-test: mapped page did not read back");
    }

    kprintf("VMM test    : frame %p at %p, read back OK\n",
            (void *)frame, (void *)VMM_TEST_BASE);
}

/*
 * Milestone 7 demo. Three threads share one CPU:
 *
 *   - two spinners that never call thread_yield(), so any interleaving
 *     between them can only come from the timer preempting them;
 *   - one sleeper that blocks for a while and must be woken by IRQ0.
 *
 * The boot test asserts the resulting order, which a cooperative scheduler
 * cannot produce.
 */
#define THREAD_ITERATIONS  3
#define THREAD_SPIN_TICKS  12   /* ticks a spinner burns between prints */
#define SLEEP_ITERATIONS   2
#define SLEEP_MILLISECONDS 40

static void spinner_thread(void *argument) {
    int id = (int)(uintptr_t)argument;

    for (int i = 0; i < THREAD_ITERATIONS; i++) {
        kprintf("Thread %d : iteration %d\n", id, i);

        /* Busy-wait on the timer without yielding. If this thread is not
         * preempted, the other spinner never gets to print at all. */
        uint64_t start = timer_ticks();
        while (timer_ticks() - start < THREAD_SPIN_TICKS) {
            __asm__ volatile("" : : : "memory");
        }
    }

    kprintf("Thread %d : done\n", id);
    thread_exit();
}

static void sleeper_thread(void *argument) {
    (void)argument;

    for (int i = 0; i < SLEEP_ITERATIONS; i++) {
        uint64_t before = timer_ticks();
        kprintf("Sleeper %d : blocked\n", i);
        thread_sleep_ms(SLEEP_MILLISECONDS);
        kprintf("Sleeper %d : woke after %llu ticks\n", i,
                timer_ticks() - before);
    }

    kprintf("Sleeper    : done\n");
    thread_exit();
}

/*
 * Milestone 8, native applications.
 *
 * The order below is the design, not a convenience:
 *
 *   1. The loader's own tests run first, before a single process exists, so a
 *      parser bug is a clean panic instead of a crash with a process in the
 *      way. They never touch the disk: the images are built in memory.
 *   2. Each application then runs to completion on its own, and the kernel
 *      asserts its exit status. A program that printed nothing and exited with
 *      the wrong code cannot pass silently.
 *   3. Two copies of the spinner run concurrently. They map the same virtual
 *      addresses in different address spaces and print different messages from
 *      their own stacks, so the log shows preemption across CR3 switches and
 *      address-space isolation at the same time.
 *   4. Refusals: a missing path, a text file, a truncated header and a segment
 *      that points outside its file. Each must come back with the documented
 *      error and leave no space, frame or descriptor behind.
 *   5. The churn loop repeats the whole load/enter/exit/reap cycle -- normal
 *      exits, faults and refused loads -- and then compares every counter with
 *      the baseline taken before it. Nothing resets those counters; a leak in
 *      any of them makes the boot test fail here.
 */

#define APP_CHURN_RUNS   10
#define FAULT_CHURN_RUNS 5
#define REJECT_CHURN_RUNS 15

static void wait_for_threads(void) {
    while (thread_live_count() > 1) {
        /*
         * The idle thread is the only context that can turn raw keystrokes
         * into lines while another thread is blocked on the console. Without
         * this poll a program reading stdin would wait forever for a line the
         * interrupt handler deliberately does not assemble.
         */
        console_input_poll();
        __asm__ volatile("hlt");
        thread_yield();
    }
    /*
     * A thread counts as finished the moment it calls thread_exit(); its
     * control block and stack stay on the zombie list until a later
     * schedule() frees them. Reap explicitly here, from the idle thread, so the
     * process slot, address space and descriptors are gone before the caller
     * inspects the process -- that is the whole point of the leak checks.
     */
    scheduler_reap_all();
}

static const char *process_error_text(enum process_error error) {
    switch (error) {
        case PROCESS_OK: return "ok";
        case PROCESS_ERR_ARGUMENT: return "bad process specification";
        case PROCESS_ERR_NOT_FOUND: return "no such file";
        case PROCESS_ERR_NOT_FILE: return "not a regular file";
        case PROCESS_ERR_ELF: return "not a loadable ELF";
        case PROCESS_ERR_STACK: return "arguments do not fit the stack";
        case PROCESS_ERR_MEMORY: return "out of memory";
        case PROCESS_ERR_NO_SLOT: return "no free process slot";
    }
    return "unknown";
}

/*
 * Create a process or panic with the reason. Used only where the kernel itself
 * would be broken if the load failed; the rejection tests call
 * process_create() directly so they can check the error.
 */
static struct process *create_or_panic(const struct process_spec *spec) {
    enum process_error error = PROCESS_OK;
    enum elf_status elf = ELF_OK;
    struct process *process = process_create(spec, &error, &elf);
    if (process == NULL) {
        kprintf("Process     : %s could not be loaded: %s (%s)\n", spec->path,
                process_error_text(error), elf_status_name(elf));
        panic("user: an application could not be loaded");
    }
    return process;
}

/* Run one process to completion and require its exit status. */
static void run_application(const struct process_spec *spec,
                            uint64_t expected_status) {
    struct process *process = create_or_panic(spec);
    uint32_t pid = process_pid(process);
    uint64_t space = process_space(process);
    uint64_t entry = process_entry_point(process);
    uint64_t stack = process_stack_pointer(process);

    kprintf("Process %u   : %s, cr3 %p, entry %p, rsp %p\n", pid, spec->path,
            (void *)space, (void *)entry, (void *)stack);

    if (!process_start(process)) {
        panic("user: could not create the thread for a process");
    }
    wait_for_threads();

    if (process_live(process)) {
        panic("user: a finished process was not reaped");
    }
    if (!process_finished(process)) {
        panic("user: a reaped process has no exit status");
    }
    uint64_t status = process_exit_status(process);
    if (status != expected_status) {
        kprintf("Process %u   : exit status %llu, expected %llu\n", pid, status,
                expected_status);
        panic("user: unexpected application exit status");
    }
    if (status == PROCESS_STATUS_FAULTED) {
        kprintf("Process %u   : killed by a user-mode exception, only that "
                "process\n",
                pid);
    } else {
        kprintf("Process %u   : exited with status %llu\n", pid, status);
    }
}

/* Same as run_application() without the per-run log lines. */
static uint64_t run_quietly(const struct process_spec *spec) {
    struct process *process = create_or_panic(spec);
    if (!process_start(process)) {
        panic("churn: could not create the thread for a process");
    }
    wait_for_threads();
    if (process_live(process)) {
        panic("churn: a finished process was not reaped");
    }
    return process_exit_status(process);
}

static void application_demo(void) {
    static const char *const hello_argv[] = {"/BIN/HELLO.ELF"};
    static const char *const argvtest_argv[] = {"/BIN/ARGVTEST.ELF", "alpha",
                                                "beta"};
    static const char *const filetest_argv[] = {"/BIN/FILETEST.ELF",
                                                "/HELLO.TXT"};
    static const char *const process_argv[] = {"/BIN/PROCESS.ELF"};
    static const char *const faulttest_argv[] = {"/BIN/FAULTTEST.ELF"};

    static const struct process_spec hello = {
        .path = "/BIN/HELLO.ELF",
        .name = "hello",
        .argv = hello_argv,
        .argc = 1,
    };
    static const struct process_spec argvtest = {
        .path = "/BIN/ARGVTEST.ELF",
        .name = "argvtest",
        .argv = argvtest_argv,
        .argc = 3,
    };
    static const struct process_spec filetest = {
        .path = "/BIN/FILETEST.ELF",
        .name = "filetest",
        .argv = filetest_argv,
        .argc = 2,
    };
    static const struct process_spec process_info = {
        .path = "/BIN/PROCESS.ELF",
        .name = "process",
        .argv = process_argv,
        .argc = 1,
    };
    static const struct process_spec faulttest = {
        .path = "/BIN/FAULTTEST.ELF",
        .name = "faulttest",
        .argv = faulttest_argv,
        .argc = 1,
    };

    kprintf("User mode   : ELF64 loaded from FAT32 through the VFS, entered in "
            "ring 3, int 0x%02x (DPL 3)\n",
            (unsigned)SYS_SYSCALL_VECTOR);

    run_application(&hello, 0);
    run_application(&argvtest, 0);
    run_application(&filetest, 0);
    run_application(&process_info, 7);
    run_application(&faulttest, PROCESS_STATUS_FAULTED);
}

/*
 * Two processes, one executable, the same virtual layout. The kernel resolves
 * the entry point and the initial stack pointer through each process's own
 * page tables before either starts: the addresses match, the frames must not.
 */
static void isolation_demo(void) {
    static const char *const first_argv[] = {"/BIN/SPINNER.ELF",
                                             "process A private page\n"};
    static const char *const second_argv[] = {"/BIN/SPINNER.ELF",
                                              "process B private page\n"};
    static const struct process_spec first_spec = {
        .path = "/BIN/SPINNER.ELF",
        .name = "spinner-a",
        .argv = first_argv,
        .argc = 2,
    };
    static const struct process_spec second_spec = {
        .path = "/BIN/SPINNER.ELF",
        .name = "spinner-b",
        .argv = second_argv,
        .argc = 2,
    };

    struct process *first = create_or_panic(&first_spec);
    struct process *second = create_or_panic(&second_spec);

    uint64_t first_space = process_space(first);
    uint64_t second_space = process_space(second);
    uint64_t entry = process_entry_point(first);
    uint64_t stack = process_stack_pointer(first);

    if (first_space == second_space) {
        panic("isolation: two processes share one address space");
    }
    if (stack != process_stack_pointer(second) ||
        entry != process_entry_point(second)) {
        panic("isolation: the two processes were given different layouts");
    }

    uint64_t first_code = vmm_space_translate(first_space, entry);
    uint64_t second_code = vmm_space_translate(second_space, entry);
    uint64_t first_stack = vmm_space_translate(first_space, stack);
    uint64_t second_stack = vmm_space_translate(second_space, stack);
    if (first_code == 0 || second_code == 0 || first_stack == 0 ||
        second_stack == 0) {
        panic("isolation: a probe address is not mapped");
    }
    if (first_code == second_code || first_stack == second_stack) {
        panic("isolation: two processes share a physical page");
    }

    kprintf("Isolation   : %llu spaces, %p -> frames %p / %p, rsp %p -> frames "
            "%p / %p\n",
            vmm_user_space_count(), (void *)entry, (void *)first_code,
            (void *)second_code, (void *)stack, (void *)first_stack,
            (void *)second_stack);

    if (!process_start(first) || !process_start(second)) {
        panic("isolation: could not start the spinner processes");
    }
    wait_for_threads();

    for (int i = 0; i < 2; i++) {
        struct process *process = (i == 0) ? first : second;
        if (process_live(process) || !process_finished(process) ||
            process_exit_status(process) != 0) {
            panic("isolation: a spinner did not exit cleanly");
        }
    }
    kprintf("Isolation   : both spinners exited 0 after spinning in ring 3\n");
}

/*
 * Loads that must be refused. Each one is a different layer of the path: the
 * VFS cannot resolve the path, the VFS finds a directory, the file is not an
 * ELF, and the ELF header is well-formed but truncates or lies about its
 * segments.
 */
struct rejection_case {
    const char *path;
    enum process_error error;
    enum elf_status elf;
};

static void rejection_demo(void) {
    static const struct rejection_case cases[] = {
        {"/BIN/MISSING.ELF", PROCESS_ERR_NOT_FOUND, ELF_OK},
        {"/", PROCESS_ERR_NOT_FILE, ELF_OK},
        {"/BIN/NOTELF.TXT", PROCESS_ERR_ELF, ELF_ERR_MAGIC},
        {"/BIN/BADTRUNC.ELF", PROCESS_ERR_ELF, ELF_ERR_TRUNCATED},
        {"/BIN/BADSEG.ELF", PROCESS_ERR_ELF, ELF_ERR_SEGMENT_RANGE},
    };
    const uint64_t count = sizeof(cases) / sizeof(cases[0]);
    uint64_t spaces = vmm_user_space_count();
    uint64_t frames = vmm_user_frame_count();

    for (uint64_t i = 0; i < count; i++) {
        const char *argv[1] = {cases[i].path};
        struct process_spec spec = {
            .path = cases[i].path,
            .name = "rejected",
            .argv = argv,
            .argc = 1,
        };
        enum process_error error = PROCESS_OK;
        enum elf_status elf = ELF_OK;
        struct process *process = process_create(&spec, &error, &elf);
        if (process != NULL) {
            panic("reject: an unusable file was loaded as a process");
        }
        if (error != cases[i].error) {
            kprintf("Reject      : %s reported \"%s\", expected \"%s\"\n",
                    cases[i].path, process_error_text(error),
                    process_error_text(cases[i].error));
            panic("reject: wrong process error");
        }
        if (cases[i].elf != ELF_OK && elf != cases[i].elf) {
            kprintf("Reject      : %s reported ELF \"%s\", expected \"%s\"\n",
                    cases[i].path, elf_status_name(elf),
                    elf_status_name(cases[i].elf));
            panic("reject: wrong ELF status");
        }
        kprintf("Reject      : %s -> %s (%s)\n", cases[i].path,
                process_error_text(error), elf_status_name(elf));
    }

    if (vmm_user_space_count() != spaces || vmm_user_frame_count() != frames) {
        panic("reject: a refused load left an address space behind");
    }
    kprintf("Reject      : %llu refusals, no address space, frame or descriptor "
            "left behind\n",
            count);
}

/*
 * The mandatory stability test. Every counter is read before the loop and
 * compared after it; apart from the process and thread totals (which count
 * events, not resources), nothing may change.
 */
static void churn_demo(uint64_t heap_baseline) {
    static const char *const hello_argv[] = {"/BIN/HELLO.ELF"};
    static const char *const fault_argv[] = {"/BIN/FAULTTEST.ELF"};
    static const struct process_spec hello = {
        .path = "/BIN/HELLO.ELF",
        .name = "churn-hello",
        .argv = hello_argv,
        .argc = 1,
    };
    static const struct process_spec faulttest = {
        .path = "/BIN/FAULTTEST.ELF",
        .name = "churn-fault",
        .argv = fault_argv,
        .argc = 1,
    };
    static const char *const rejected_paths[] = {
        "/BIN/MISSING.ELF",
        "/BIN/NOTELF.TXT",
        "/BIN/BADTRUNC.ELF",
    };

    uint64_t spaces = vmm_user_space_count();
    uint64_t frames = vmm_user_frame_count();
    uint64_t faults = user_fault_count();
    uint64_t loads = 0;
    uint64_t failed = 0;
    uint64_t expected_faults = faults + FAULT_CHURN_RUNS;

    for (uint32_t i = 0; i < APP_CHURN_RUNS; i++) {
        if (run_quietly(&hello) != 0) {
            panic("churn: hello did not exit with status 0");
        }
        loads++;
    }

    for (uint32_t i = 0; i < FAULT_CHURN_RUNS; i++) {
        if (run_quietly(&faulttest) != PROCESS_STATUS_FAULTED) {
            panic("churn: faulttest was not recorded as faulted");
        }
    }

    for (uint32_t i = 0; i < REJECT_CHURN_RUNS; i++) {
        const char *path = rejected_paths[i % 3];
        const char *argv[1] = {path};
        struct process_spec spec = {
            .path = path,
            .name = "churn-reject",
            .argv = argv,
            .argc = 1,
        };
        if (process_create(&spec, NULL, NULL) != NULL) {
            panic("churn: a broken executable was loaded");
        }
        failed++;
    }

    if (vmm_user_space_count() != spaces) {
        panic("churn: address spaces leaked");
    }
    if (vmm_user_frame_count() != frames) {
        panic("churn: user frames leaked");
    }
    if (heap_used_bytes() != heap_baseline) {
        panic("churn: kernel heap leaked");
    }
    if (process_live_count() != 0) {
        panic("churn: a process slot was never released");
    }
    if (thread_live_count() != 1) {
        panic("churn: a thread outlived its process");
    }
    if (fd_total_open_files() != 0) {
        panic("churn: a file descriptor leaked");
    }
    if (user_fault_count() != expected_faults) {
        panic("churn: fault count does not match the faulting runs");
    }

    kprintf("Churn       : %llu loads, %llu faults, %llu refused loads; heap "
            "%llu, spaces %llu, frames %llu, live processes %llu, threads "
            "%llu, open fds %llu\n",
            loads, FAULT_CHURN_RUNS, failed, heap_used_bytes(),
            vmm_user_space_count(), vmm_user_frame_count(), process_live_count(),
            thread_live_count(), fd_total_open_files());
}

/*
 * Milestone 9: the process lifecycle, end to end.
 *
 * Every line below is a real ELF program doing the work from ring 3: fork
 * copies address spaces, exec replaces an image transactionally, wait blocks
 * in the scheduler, pipes carry 2000 bytes through a 1024-byte buffer, sleepers
 * wake in deadline order, the directory tree is enumerated through the VFS,
 * and a parent exits leaving an orphan that the kernel adopts.
 *
 * The shell commands run the same shell binary the interactive test types
 * into, in its -c mode, so a broken parser or a broken syscall fails here
 * first. The last command is deliberately unknown: the shell must fork, fail
 * to exec, report it and exit with 127.
 */
#define LIFECYCLE_CHURN_RUNS 3

static void run_named_application(const char *path, const char *name,
                                  uint64_t expected_status) {
    const char *argv[1] = {path};
    const struct process_spec spec = {
        .path = path,
        .name = name,
        .argv = argv,
        .argc = 1,
    };
    run_application(&spec, expected_status);
}

static void run_shell_command(const char *command, uint64_t expected_status) {
    const char *argv[3] = {"SHELL.ELF", "-c", command};
    const struct process_spec spec = {
        .path = "/BIN/SHELL.ELF",
        .name = "shell",
        .argv = argv,
        .argc = 3,
    };
    run_application(&spec, expected_status);
}

/* Kernel-side directory walk: the same VFS interface the shell's ls uses. */
static void directory_demo(void) {
    struct vfs_node root;
    if (!vfs_lookup("/", &root) || root.type != VFS_NODE_DIRECTORY) {
        panic("dir: the root of the mounted volume is not a directory");
    }

    struct vfs_dirent entry;
    uint64_t count = 0;
    bool saw_bin = false;
    bool saw_hello = false;
    bool saw_long = false;
    while (vfs_readdir(&root, count, &entry)) {
        if (entry.type == VFS_NODE_DIRECTORY &&
            entry.name[0] == 'B' && entry.name[1] == 'I' &&
            entry.name[2] == 'N' && entry.name[3] == '\0') {
            saw_bin = true;
        }
        if (entry.type == VFS_NODE_FILE && entry.name[0] == 'H' &&
            entry.name[1] == 'E' && entry.name[2] == 'L' &&
            entry.name[3] == 'L' && entry.name[4] == 'O' &&
            entry.name[5] == '.' && entry.name[6] == 'T' &&
            entry.name[7] == 'X' && entry.name[8] == 'T' &&
            entry.name[9] == '\0') {
            saw_hello = true;
            if (entry.size != 27) {
                kprintf("Dir check   : /HELLO.TXT is %llu bytes\n",
                        entry.size);
                panic("dir: /HELLO.TXT has the wrong size");
            }
        }
        if (entry.name[0] == 'L' && entry.name[1] == 'O' &&
            entry.name[2] == 'N' && entry.name[3] == 'G') {
            saw_long = true;
        }
        count++;
    }
    if (!saw_bin || !saw_hello || !saw_long) {
        panic("dir: an expected root entry was not enumerated");
    }

    /* Past the end is end of directory, again and again. */
    if (vfs_readdir(&root, count, &entry) ||
        vfs_readdir(&root, count + 100, &entry)) {
        panic("dir: enumeration did not stop at the end of the directory");
    }

    struct vfs_node empty;
    if (!vfs_lookup("/EMPTY", &empty) || empty.type != VFS_NODE_DIRECTORY) {
        panic("dir: /EMPTY is missing or not a directory");
    }
    if (vfs_readdir(&empty, 0, &entry)) {
        panic("dir: the empty directory listed an entry");
    }

    struct vfs_node deep;
    if (!vfs_lookup("/LEVEL1/LEVEL2/DEEP.TXT", &deep) ||
        deep.type != VFS_NODE_FILE || deep.size == 0) {
        panic("dir: the nested test file is missing");
    }

    kprintf("Dir check   : %llu root entries, /EMPTY empty, nested file %llu "
            "bytes, long name found\n",
            count, deep.size);
}

static void lifecycle_demo(void) {
    kprintf("Lifecycle   : fork, exec, wait, pipes, sleep, process info and "
            "directories from ring 3\n");

    run_named_application("/BIN/FORKTEST.ELF", "forktest", 0);
    run_named_application("/BIN/EXECTEST.ELF", "exectest", 0);
    run_named_application("/BIN/WAITTEST.ELF", "waittest", 0);
    run_named_application("/BIN/PIPETEST.ELF", "pipetest", 0);
    run_named_application("/BIN/SLEEPTEST.ELF", "sleeptest", 0);
    run_named_application("/BIN/PROCESSTEST.ELF", "processtest", 0);
    run_named_application("/BIN/DIRTEST.ELF", "dirtest", 0);
    run_named_application("/BIN/ORPHANTEST.ELF", "orphantest", 0);

    directory_demo();

    run_shell_command("help", 0);
    run_shell_command("echo milestone nine", 0);
    run_shell_command("pwd", 0);
    run_shell_command("ls /", 0);
    run_shell_command("ls /LEVEL1/LEVEL2", 0);
    run_shell_command("cat /HELLO.TXT", 0);
    run_shell_command("ps", 0);
    run_shell_command("mem", 0);
    run_shell_command("uptime", 0);
    run_shell_command("cd /BIN", 0);
    run_shell_command("hello", 0);
    run_shell_command("ls", 0);
    run_shell_command("nosuchcommand", 127);
}

/*
 * Repeated lifecycle work, with every counter compared to its baseline: fork
 * families, orphans, pipes and exec all allocate and free address spaces,
 * frames, threads, descriptors and pipe buffers. Nothing resets a counter, so
 * a leak in any of them fails here.
 */
static void lifecycle_churn_demo(uint64_t heap_baseline) {
    uint64_t spaces = vmm_user_space_count();
    uint64_t frames = vmm_user_frame_count();
    uint64_t pipes = pipe_live_count();
    uint64_t created = 0;

    for (uint32_t i = 0; i < LIFECYCLE_CHURN_RUNS; i++) {
        created += 5; /* forktest: itself + 4 children */
        if (run_quietly(&(struct process_spec){
                .path = "/BIN/FORKTEST.ELF",
                .name = "churn-fork",
                .argv = (const char *const[]){"/BIN/FORKTEST.ELF"},
                .argc = 1,
            }) != 0) {
            panic("churn: forktest did not exit cleanly");
        }

        created += 2; /* orphantest: itself + 1 child */
        if (run_quietly(&(struct process_spec){
                .path = "/BIN/ORPHANTEST.ELF",
                .name = "churn-orphan",
                .argv = (const char *const[]){"/BIN/ORPHANTEST.ELF"},
                .argc = 1,
            }) != 0) {
            panic("churn: orphantest did not exit cleanly");
        }

        created += 2; /* pipetest: itself + 1 producer */
        if (run_quietly(&(struct process_spec){
                .path = "/BIN/PIPETEST.ELF",
                .name = "churn-pipe",
                .argv = (const char *const[]){"/BIN/PIPETEST.ELF"},
                .argc = 1,
            }) != 0) {
            panic("churn: pipetest did not exit cleanly");
        }
    }

    if (vmm_user_space_count() != spaces) {
        panic("churn: lifecycle address spaces leaked");
    }
    if (vmm_user_frame_count() != frames) {
        panic("churn: lifecycle user frames leaked");
    }
    if (pipe_live_count() != pipes) {
        panic("churn: a pipe buffer leaked");
    }
    if (heap_used_bytes() != heap_baseline) {
        panic("churn: lifecycle kernel heap leaked");
    }
    if (process_live_count() != 0 || thread_live_count() != 1) {
        panic("churn: a lifecycle process or thread was not reaped");
    }
    if (fd_total_open_files() != 0) {
        panic("churn: a lifecycle file descriptor leaked");
    }
    if (scheduler_blocked_count() != 0) {
        panic("churn: a thread is still blocked after every process ended");
    }

    kprintf("Lifecycle   : %u churn rounds, %llu processes, 0 leaked spaces, "
            "frames, pipes, descriptors or heap\n",
            (unsigned)LIFECYCLE_CHURN_RUNS, created);
}

/* ------------------------------------------------------------------------- */
/* Milestone 11: allocator, copy-on-write, priorities, synchronization,      */
/* floating point and the new user-space memory interface                    */
/* ------------------------------------------------------------------------- */

static void m11_pmm_demo(void) {
    uint64_t free_before = pmm_free_frame_count();
    uint64_t shared_before = pmm_shared_frame_count();

    uint64_t frame = pmm_alloc_frame();
    if (frame == 0) {
        panic("m11: the allocator could not hand out one frame");
    }
    if (pmm_frame_refcount(frame) != 1) {
        panic("m11: a fresh frame does not start at reference count 1");
    }

    if (!pmm_frame_retain(frame) || pmm_frame_refcount(frame) != 2) {
        panic("m11: retaining a frame did not raise its reference count");
    }
    if (pmm_free_frame_count() != free_before - 1) {
        panic("m11: a shared frame was counted as free");
    }
    if (pmm_shared_frame_count() != shared_before + 1) {
        panic("m11: the shared-frame counter did not follow a retain");
    }

    pmm_free_frame(frame);
    if (pmm_frame_refcount(frame) != 1) {
        panic("m11: dropping one reference freed a shared frame");
    }
    pmm_free_frame(frame);
    if (pmm_frame_refcount(frame) != 0 ||
        pmm_free_frame_count() != free_before) {
        panic("m11: the last release did not return the frame");
    }
    if (pmm_frame_retain(frame)) {
        panic("m11: a free frame accepted a new reference");
    }

    uint64_t audited_free = 0;
    uint64_t audited_used = 0;
    uint64_t audited_shared = 0;
    if (!pmm_audit(&audited_free, &audited_used, &audited_shared)) {
        panic("m11: the frame bitmap and the allocator counters disagree");
    }
    if (audited_free != pmm_free_frame_count() ||
        audited_used != pmm_used_frame_count()) {
        panic("m11: the audited frame totals do not match the counters");
    }

    kprintf("PMM audit   : %llu frames free, %llu used, %llu shared, "
            "refcount 1->2->1->0 verified, 0 double frees\n",
            audited_free, audited_used, audited_shared);
}

static void m11_vmm_demo(void) {
    const uint64_t virtual = 0x0000000020000000ULL;
    const uint64_t pattern = 0x4543484F53434F57ULL; /* "ECHOSCOW" */

    /*
     * Baseline before anything is created: the two PML4 roots, the page-table
     * frames the mapping and the clone need, the data frame and its private
     * copy must all be back in the allocator by the end.
     */
    uint64_t free_before = pmm_free_frame_count();

    uint64_t parent = vmm_create_space();
    uint64_t child = vmm_create_space();
    if (parent == 0 || child == 0) {
        panic("m11: could not create the copy-on-write test spaces");
    }
    uint64_t frame = pmm_alloc_frame();
    if (frame == 0) {
        panic("m11: no frame for the copy-on-write test");
    }
    *(volatile uint64_t *)vmm_phys_to_virt(frame) = pattern;
    if (!vmm_space_map_page(parent, virtual, frame,
                            VMM_PRESENT | VMM_WRITABLE | VMM_USER)) {
        panic("m11: mapping the copy-on-write page failed");
    }

    if (!vmm_space_clone_cow(child, parent)) {
        panic("m11: the copy-on-write clone failed");
    }
    if (pmm_frame_refcount(frame) != 2) {
        panic("m11: the clone did not retain the shared frame");
    }
    if ((vmm_space_page_flags(parent, virtual) & VMM_WRITABLE) != 0 ||
        (vmm_space_page_flags(child, virtual) & VMM_WRITABLE) != 0) {
        panic("m11: a shared page stayed writable");
    }
    if (!vmm_space_is_cow(parent, virtual) ||
        !vmm_space_is_cow(child, virtual)) {
        panic("m11: a shared page is missing its copy-on-write marker");
    }
    if (vmm_space_translate(parent, virtual) != frame ||
        vmm_space_translate(child, virtual) != frame) {
        panic("m11: the clone did not share the physical frame");
    }

    if (!vmm_space_resolve_cow(child, virtual)) {
        panic("m11: resolving a copy-on-write page failed");
    }
    uint64_t private_frame = vmm_space_translate(child, virtual);
    if (private_frame == 0 || private_frame == frame) {
        panic("m11: the writer did not get a private frame");
    }
    if (*(volatile uint64_t *)vmm_phys_to_virt(private_frame) != pattern) {
        panic("m11: the private copy did not inherit the page contents");
    }
    if (pmm_frame_refcount(frame) != 1) {
        panic("m11: resolving did not drop the shared reference");
    }
    *(volatile uint64_t *)vmm_phys_to_virt(private_frame) = 0;
    if (*(volatile uint64_t *)vmm_phys_to_virt(frame) != pattern) {
        panic("m11: the private write reached the original frame");
    }

    if (!vmm_space_unmap_page(parent, virtual)) {
        panic("m11: unmapping the original page failed");
    }
    if (pmm_frame_refcount(frame) != 0) {
        panic("m11: the unmapped frame still has references");
    }
    vmm_space_destroy(parent);
    vmm_space_destroy(child);
    if (pmm_free_frame_count() != free_before) {
        kprintf("m11 debug: free %llu -> %llu, used %llu, user frames %llu, "
                "tables %llu, spaces %llu\n",
                free_before, pmm_free_frame_count(), pmm_used_frame_count(),
                vmm_user_frame_count(), vmm_user_table_count(),
                vmm_user_space_count());
        panic("m11: the copy-on-write test leaked a frame");
    }

    kprintf("VMM COW     : 1 frame shared by 2 spaces, write copied it, "
            "unmap released it, 0 frames leaked\n");
}

static volatile int priority_first = -1;
static volatile uint64_t priority_sequence;

static void priority_worker(void *arg) {
    int id = (int)(uintptr_t)arg;
    if (atomic_fetch_add(&priority_sequence, 1) == 0) {
        priority_first = id;
    }
    for (int i = 0; i < 4; i++) {
        thread_yield();
    }
}

/* Wait for every worker created by a test to finish and be reaped. */
static void m11_wait_threads(const char *what) {
    while (thread_live_count() > 1) {
        console_input_poll();
        __asm__ volatile("hlt");
        thread_yield();
    }
    scheduler_reap_all();
    if (thread_live_count() != 1) {
        panic(what);
    }
}

static void m11_priority_demo(void) {
    priority_first = -1;
    priority_sequence = 0;

    struct thread *low =
        thread_create_pending("prio-low", priority_worker, (void *)(uintptr_t)1);
    struct thread *high =
        thread_create_pending("prio-high", priority_worker, (void *)(uintptr_t)2);
    if (low == NULL || high == NULL) {
        panic("m11: could not create the priority test threads");
    }
    scheduler_set_priority(low, THREAD_PRIORITY_MIN + 2);
    scheduler_set_priority(high, THREAD_PRIORITY_MAX - 2);
    thread_start(low);
    thread_start(high);

    m11_wait_threads("m11: a priority test thread did not finish");
    if (priority_first != 2) {
        panic("m11: the low-priority thread ran before the high-priority one");
    }
    kprintf("Scheduler   : priority %d ran before priority %d, ties keep "
            "round-robin\n",
            THREAD_PRIORITY_MAX - 2, THREAD_PRIORITY_MIN + 2);
}

static struct mutex sync_mutex;
static struct spinlock sync_spinlock;
static struct semaphore sync_semaphore;
static struct mutex sync_cv_mutex;
static struct condvar sync_condvar;
static volatile uint64_t sync_counter;
static volatile uint64_t sync_spin_counter;
static volatile int sync_flag;
static volatile int sync_semaphore_seen;

static void mutex_worker(void *arg) {
    (void)arg;
    for (int i = 0; i < 250; i++) {
        mutex_lock(&sync_mutex);
        uint64_t value = sync_counter;
        for (volatile int spin = 0; spin < 40; spin++) {
        }
        sync_counter = value + 1;
        mutex_unlock(&sync_mutex);
        thread_yield();
    }
}

static void spinlock_worker(void *arg) {
    (void)arg;
    for (int i = 0; i < 250; i++) {
        uint64_t flags = spin_lock_irqsave(&sync_spinlock);
        sync_spin_counter++;
        spin_unlock_irqrestore(&sync_spinlock, flags);
    }
}

static void semaphore_worker(void *arg) {
    (void)arg;
    semaphore_wait(&sync_semaphore);
    sync_semaphore_seen = 1;
}

static void condvar_waiter(void *arg) {
    (void)arg;
    mutex_lock(&sync_cv_mutex);
    while (!sync_flag) {
        condvar_wait(&sync_condvar, &sync_cv_mutex);
    }
    mutex_unlock(&sync_cv_mutex);
}

static void condvar_setter(void *arg) {
    (void)arg;
    mutex_lock(&sync_cv_mutex);
    sync_flag = 1;
    condvar_broadcast(&sync_condvar);
    mutex_unlock(&sync_cv_mutex);
}

static void m11_sync_demo(uint64_t heap_baseline) {
    mutex_init(&sync_mutex);
    spin_init(&sync_spinlock);
    semaphore_init(&sync_semaphore, 0);
    mutex_init(&sync_cv_mutex);
    condvar_init(&sync_condvar);
    sync_counter = 0;
    sync_spin_counter = 0;
    sync_flag = 0;
    sync_semaphore_seen = 0;

    if (thread_create("mutex-a", mutex_worker, NULL) == NULL ||
        thread_create("mutex-b", mutex_worker, NULL) == NULL) {
        panic("m11: could not create the mutex test threads");
    }
    m11_wait_threads("m11: a mutex test thread did not finish");
    if (sync_counter != 500) {
        panic("m11: the mutex did not serialize its two workers");
    }

    if (thread_create("spin-a", spinlock_worker, NULL) == NULL ||
        thread_create("spin-b", spinlock_worker, NULL) == NULL) {
        panic("m11: could not create the spinlock test threads");
    }
    m11_wait_threads("m11: a spinlock test thread did not finish");
    if (sync_spin_counter != 500) {
        panic("m11: the spinlock lost an update");
    }

    struct thread *waiter =
        thread_create("sem-waiter", semaphore_worker, NULL);
    if (waiter == NULL) {
        panic("m11: could not create the semaphore waiter");
    }
    thread_yield();
    if (sync_semaphore_seen) {
        panic("m11: the semaphore let its waiter through before a post");
    }
    semaphore_post(&sync_semaphore);
    m11_wait_threads("m11: the semaphore waiter did not finish");
    if (!sync_semaphore_seen || sync_semaphore.count != 0) {
        panic("m11: the semaphore did not hand its token to the waiter");
    }

    if (thread_create("cv-waiter", condvar_waiter, NULL) == NULL) {
        panic("m11: could not create the condition-variable waiter");
    }
    thread_yield();
    if (sync_flag) {
        panic("m11: the condition variable was set before anyone set it");
    }
    if (thread_create("cv-setter", condvar_setter, NULL) == NULL) {
        panic("m11: could not create the condition-variable setter");
    }
    m11_wait_threads("m11: the condition-variable threads did not finish");
    if (!sync_flag || wait_queue_count(&sync_condvar.queue) != 0) {
        panic("m11: the condition variable did not wake its waiter");
    }
    if (heap_used_bytes() != heap_baseline) {
        panic("m11: the synchronization test leaked kernel heap");
    }

    kprintf("Sync        : mutex 500/500, spinlock 500/500, semaphore "
            "handshake, condvar wakeup, 0 leaked stacks\n");
}

/*
 * Heap stress and diagnostics. Sizes come from a fixed linear congruential
 * sequence so a failure is reproducible, every block is filled with a pattern
 * that depends only on its index and offset, half the blocks are released and
 * reallocated at different sizes, and then every byte is checked. The heap must
 * end exactly where it started: the live counter, the list walk and the
 * high-water mark together show that splitting, coalescing and reuse did not
 * corrupt or leak anything.
 */
#define M11_HEAP_BLOCKS 48

static void m11_heap_pattern(uint8_t *block, uint64_t size, uint64_t tag) {
    for (uint64_t i = 0; i < size; i++) {
        block[i] = (uint8_t)(tag * 37 + i * 11 + 3);
    }
}

static bool m11_heap_pattern_ok(const uint8_t *block, uint64_t size,
                                uint64_t tag) {
    for (uint64_t i = 0; i < size; i++) {
        if (block[i] != (uint8_t)(tag * 37 + i * 11 + 3)) {
            return false;
        }
    }
    return true;
}

static void m11_heap_demo(uint64_t heap_baseline) {
    static uint8_t *blocks[M11_HEAP_BLOCKS];
    static uint64_t sizes[M11_HEAP_BLOCKS];
    uint64_t live_before = heap_live_bytes();
    uint64_t peak_before = heap_peak_bytes();
    uint64_t failures_before = heap_failure_total();
    uint64_t state = 0x9e3779b97f4a7c15ULL;

    for (uint64_t i = 0; i < M11_HEAP_BLOCKS; i++) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        sizes[i] = 32 + ((state >> 33) % 353); /* 32..384 bytes */
        blocks[i] = kmalloc(sizes[i]);
        if (blocks[i] == NULL) {
            panic("m11: the heap stress test could not allocate");
        }
        m11_heap_pattern(blocks[i], sizes[i], i);
    }

    /* Release every odd block and take a differently sized one in its place. */
    for (uint64_t i = 1; i < M11_HEAP_BLOCKS; i += 2) {
        kfree(blocks[i]);
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        sizes[i] = 16 + ((state >> 31) % 241); /* 16..256 bytes */
        blocks[i] = kmalloc(sizes[i]);
        if (blocks[i] == NULL) {
            panic("m11: the heap stress test could not reuse freed memory");
        }
        m11_heap_pattern(blocks[i], sizes[i], i + 128);
    }

    for (uint64_t i = 0; i < M11_HEAP_BLOCKS; i++) {
        uint64_t tag = (i & 1) != 0 ? i + 128 : i;
        if (!m11_heap_pattern_ok(blocks[i], sizes[i], tag)) {
            panic("m11: the heap corrupted a block it allocated");
        }
        kfree(blocks[i]);
    }

    if (heap_live_bytes() != live_before) {
        panic("m11: the heap live counter did not return to its baseline");
    }
    if (heap_used_bytes() != heap_baseline) {
        panic("m11: the heap stress test leaked kernel heap");
    }
    if (heap_failure_total() != failures_before) {
        panic("m11: the heap refused an allocation during the stress test");
    }
    if (heap_peak_bytes() < peak_before) {
        panic("m11: the heap high-water mark went backwards");
    }

    kprintf("Heap diag   : live %llu bytes, peak %llu, largest free %llu, "
            "%llu allocations, %llu refusals\n",
            heap_live_bytes(), heap_peak_bytes(),
            heap_largest_free_bytes(), heap_allocation_total(),
            heap_failure_total());
}

static void m11_userspace_demo(uint64_t heap_baseline) {
    uint64_t processes = process_count();
    uint64_t exits = syscall_exit_count();
    uint64_t faults = user_fault_count();
    uint64_t kills = process_kill_count();

    if (run_quietly(&(struct process_spec){
            .path = "/BIN/MMAPTEST.ELF",
            .name = "mmaptest",
            .argv = (const char *const[]){"/BIN/MMAPTEST.ELF"},
            .argc = 1,
        }) != 0) {
        panic("m11: mmaptest did not exit cleanly");
    }

    if (run_quietly(&(struct process_spec){
            .path = "/BIN/FPUTEST.ELF",
            .name = "fputest",
            .argv = (const char *const[]){"/BIN/FPUTEST.ELF"},
            .argc = 1,
        }) != 0) {
        panic("m11: fputest did not exit cleanly");
    }

    if (run_quietly(&(struct process_spec){
            .path = "/BIN/BADCALL.ELF",
            .name = "badcall",
            .argv = (const char *const[]){"/BIN/BADCALL.ELF"},
            .argc = 1,
        }) != 0) {
        panic("m11: badcall did not exit cleanly");
    }

    /* mmaptest: parent + COW child + two contained-fault children.
     * fputest: parent + three arithmetic children.
     * badcall: one process, no children. */
    if (process_count() != processes + 9) {
        panic("m11: unexpected process count from the memory tests");
    }
    if (syscall_exit_count() != exits + 7) {
        panic("m11: unexpected exit count from the memory tests");
    }
    if (user_fault_count() != faults + 2 ||
        process_kill_count() != kills + 2) {
        panic("m11: the memory tests did not contain exactly two faults");
    }

    if (heap_used_bytes() != heap_baseline) {
        panic("m11: the user memory tests leaked kernel heap");
    }
    if (vmm_user_space_count() != 0 || vmm_user_frame_count() != 0) {
        panic("m11: an address space survived the memory tests");
    }
    if (process_live_count() != 0 || thread_live_count() != 1 ||
        fd_total_open_files() != 0 || pipe_live_count() != 0 ||
        scheduler_blocked_count() != 0) {
        panic("m11: a process, thread, descriptor or pipe outlived its test");
    }

    kprintf("User memory : mmap/demand/COW/mprotect/munmap from ring 3, "
            "2 contained faults, 0 leaked frames\n");
    kprintf("FPU test    : SSE arithmetic, live XMM across switches, MXCSR "
            "isolated between 4 processes\n");
    kprintf("Bad calls   : null/wild pointers, wrapped lengths, bad "
            "descriptors and misaligned mappings refused\n");
}

/*
 * Milestone 14: the shell's own edge cases, each one a real `-c` command run
 * in the same binary the interactive test types into. They come after the
 * exact Milestone 8/9 totals have been asserted, so they cannot perturb those
 * numbers. The expected status is the shell's documented contract:
 *
 *   0   the command ran (a pipeline reports its last stage)
 *   2   the line was refused as unparsable
 *
 * Every refusal has to print its message and every accepted line has to print
 * its output; the expected-log lines check the text, so a parser that silently
 * dropped a quote, an empty word or a trailing backslash fails here.
 */
static void shell_edge_demo(void) {
    kprintf("Shell edge  : quotes, escapes, empty words, pipelines and "
            "refusals from ring 3\n");

    run_shell_command("echo one\"two\"'three' four\\ five", 0);
    run_shell_command("echo '<' \"\" '>'", 0);
    run_shell_command("echo 'pre$ECHOS' \"post$ECHOS\"", 0);
    run_shell_command("echo \"a$ b\"", 0);
    run_shell_command("echo a | cat | cat | cat", 0);
    run_shell_command("cat /HELLO.TXT | cat | cat", 0);
    run_shell_command("echo A | true", 0);
    run_shell_command("echo \"unterminated", 2);
    run_shell_command("echo trailing\\", 2);
    run_shell_command("echo a | | cat", 2);
    run_shell_command("echo a | cat | cat | cat | cat", 2);

    if (vmm_user_space_count() != 0 || vmm_user_frame_count() != 0) {
        panic("shell edge: an address space or frame outlived its command");
    }
    if (process_live_count() != 0 || thread_live_count() != 1 ||
        fd_total_open_files() != 0 || pipe_live_count() != 0 ||
        scheduler_blocked_count() != 0) {
        panic("shell edge: a process, descriptor or pipe was left behind");
    }
    kprintf("Shell edge  : 11 commands, 4-stage pipelines and refusals "
            "verified, 0 leaked descriptors or pipes\n");
}

/*
 * Entry 5 (`echos.shell=1`): boot straight into the interactive shell.
 *
 * The idle thread keeps assembling console lines and reaping finished
 * processes while the shell waits for input; the shell itself is an ordinary
 * ELF64 program, exactly the one the -c commands above ran. The boot test
 * types into it through the QEMU monitor and checks the serial log.
 */
/*
 * Milestone 20: the graphics session. The kernel starts the user-space
 * graphics server, remembers its pid (which is the only process the screen is
 * ever handed to), and restarts it if it dies -- a display server crash must
 * not take the kernel with it. The text console stays detached only once the
 * server has actually mapped the screen, so a server that never starts leaves
 * the recovery console intact.
 */
static void graphics_session(void) {
    if (!gfxipc_screen_valid()) {
        kprintf("GfxSession : no 32-bit framebuffer to share, the text "
                "console stays\n");
        return;
    }

    kprintf("GfxSession : starting the user-space graphics server\n");
    for (uint32_t attempt = 1; attempt <= 3; attempt++) {
        /* `echos.stress=1` asks the graphics server for one extra client: the
         * native multi-window stress application. `echos.stress=settle` asks
         * for the same client in its test mode, which draws a grid and waits
         * for input so screenshots can be compared. Both are test-only boot
         * options, so an ordinary graphics session is unchanged. */
        const char *stress_mode = "animate";
        uint32_t argc = 1;
        if (cmdline_contains("echos.stress=settle")) {
            stress_mode = "settle";
            argc = 3;
        } else if (cmdline_contains("echos.stress=1")) {
            argc = 3;
        }
        const char *argv[3] = {"GFXSERVER.ELF", "stress", stress_mode};
        const struct process_spec spec = {
            .path = "/BIN/GFXSERVER.ELF",
            .name = "gfxserver",
            .argv = argv,
            .argc = argc,
        };

        enum process_error error = PROCESS_OK;
        enum elf_status elf = ELF_OK;
        struct process *server = process_create(&spec, &error, &elf);
        if (server == NULL) {
            kprintf("GfxSession : the graphics server could not be loaded: "
                    "%s (%s)\n",
                    process_error_text(error), elf_status_name(elf));
            break;
        }

        uint32_t pid = process_pid(server);
        gfxipc_set_server(pid);
        if (!process_start(server)) {
            kprintf("GfxSession : could not create the server's thread\n");
            gfxipc_set_server(0);
            break;
        }
        kprintf("GfxSession : graphics server pid %u (attempt %u)\n", pid,
                attempt);

        while (process_live(server)) {
            __asm__ volatile("hlt");
            thread_yield();
            scheduler_reap_all();
        }
        kprintf("GfxSession : graphics server exited with status %llu\n",
                process_exit_status(server));
        scheduler_reap_all();
        gfxipc_set_server(0);
        if (attempt < 3) {
            kprintf("GfxSession : restarting the graphics server\n");
        }
    }

    kprintf("GfxSession : graphics session ended, the kernel stays idle\n");
}

static void interactive_shell(void) {
    const char *argv[1] = {"SHELL.ELF"};
    const struct process_spec spec = {
        .path = "/BIN/SHELL.ELF",
        .name = "shell",
        .argv = argv,
        .argc = 1,
    };

    struct process *shell = create_or_panic(&spec);
    uint32_t pid = process_pid(shell);
    if (!process_start(shell)) {
        panic("shell: could not start the interactive shell");
    }
    kprintf("Shell      : interactive session started (pid %u)\n", pid);

    bool reported = false;
    for (;;) {
        console_input_poll();
        __asm__ volatile("hlt");
        thread_yield();
        scheduler_reap_all();
        if (!reported && !process_live(shell)) {
            kprintf("Shell      : session ended, exit status %llu\n",
                    process_exit_status(shell));
            reported = true;
        }
    }
}

void kmain(void) {
    serial_init();

    if (!LIMINE_BASE_REVISION_SUPPORTED(echos_base_revision)) {
        panic("Limine base revision 6 is not supported by this bootloader");
    }

    gather_boot_report();

    if (framebuffer_request.response != NULL &&
        framebuffer_request.response->framebuffer_count > 0) {
        console_init(framebuffer_request.response->framebuffers[0]);
    }
    if (!console_ready()) {
        kprintf("WARNING: no usable 32-bit linear framebuffer; "
                "output is serial only\n");
    }

    gdt_init();
    kprintf("GDT         : loaded (CS 0x08, DS 0x10, user segments, TSS 0x28)\n");

    idt_init();
    kprintf("IDT         : 256 vectors installed (0-31 exceptions, 32-47 IRQ, IST1)\n");

    /*
     * Physical frames first: the VMM takes its page-table frames from the
     * allocator, the same allocator that will serve the rest of the kernel.
     */
    uint64_t kernel_physical_end =
        report.kernel_phys + ((uint64_t)__kernel_end - report.kernel_virt);
    pmm_init(memmap_request.response, report.hhdm_offset,
              report.kernel_phys, kernel_physical_end);

    struct bootinfo_stats bootinfo = bootinfo_reserve(report.hhdm_offset);
    pmm_report();
    kprintf("Bootinfo    : %llu structures reserved (%llu bytes)\n",
            bootinfo.structures, bootinfo.bytes);

    if (!vmm_init(memmap_request.response, report.hhdm_offset,
                  report.kernel_phys, report.kernel_virt)) {
        panic("could not build the kernel page tables");
    }

    /*
     * The framebuffer lives in an MMIO aperture, so the new tables need an
     * explicit mapping for the address the console is already using.
     */
    if (report.fb_bytes != 0 && report.fb_virtual != 0 &&
        report.fb_physical != 0) {
        if (!vmm_map_fixed(report.fb_virtual, report.fb_physical,
                           report.fb_bytes,
                           VMM_WRITABLE | VMM_WRITE_THROUGH |
                               VMM_CACHE_DISABLE | VMM_NO_EXECUTE)) {
            panic("failed to map the framebuffer");
        }
    }

    /* From here on the kernel runs on its own page tables. */
    vmm_activate();
    kprintf("VMM         : 4-level paging, CR3 %p (%llu tables, NX %s)\n",
            (void *)vmm_cr3(), vmm_page_table_count(),
            vmm_nx_enabled() ? "on" : "off");

    memory_self_test();

    if (!heap_init()) {
        panic("could not map the kernel heap");
    }
    heap_self_test();

    acpi_init();
    pci_init();
    user_init();

    /*
     * Logic that does not need a device is verified before any hardware is
     * touched, so a regression names the broken component instead of hiding
     * behind a later failure. Each test prints its own SELFTEST line, which
     * the boot test requires verbatim.
     */
    if (!console_self_test()) panic("console drawing self-test failed");
    /*
     * The framebuffer is recorded once here, before any self-test and long
     * before a graphics session starts: the kernel text console has already
     * been handed the same framebuffer, and the record only describes it.
     */
    gfxipc_screen_record((uint32_t)report.fb_width,
                         (uint32_t)report.fb_height,
                         (uint32_t)(report.fb_pitch / 4), report.fb_bpp,
                         report.fb_physical, report.fb_bytes);

    /* GPU backend: detect and initialise if a VirtIO-GPU device is present;
     * otherwise the system keeps the software framebuffer renderer. */
    if (gpu_init()) {
        kprintf("GPU         : accelerated backend active\n");
    } else {
        kprintf("GPU         : software fallback active\n");
    }

    if (!desktop_self_test()) panic("graphics and window self-test failed");
    if (!gfxipc_self_test()) panic("graphics IPC self-test failed");
    if (!gpu_self_test()) panic("GPU self-test failed");
    if (!user_self_test()) panic("user management self-test failed");
    if (!gpt_self_test()) panic("GPT parser self-test failed");
    if (!net_self_test()) panic("network stack self-test failed");

    bool live = cmdline_contains("echos.live=1");
    if (live) {
        if (!bootinfo_register_live_disk()) panic("Live filesystem missing");
    } else {
        ahci_init();
    }
    storage_self_test();

    /*
     * Partition table probe. The shipped test volume is a bare FAT32
     * superfloppy, so "no GPT" is the expected result there; a real GPT disk
     * is listed instead.
     */
    struct block_device *boot_disk = block_at(0);
    if (boot_disk != NULL && gpt_parse(boot_disk)) {
        gpt_print_partitions();
    } else {
        kprintf("GPT         : no partition table on %s\n",
                boot_disk != NULL ? boot_disk->name : "(no disk)");
    }

    if (apic_init()) {
        kprintf("APIC        : enabled (xAPIC id %u, LINT0 ExtINT)\n",
                (unsigned)apic_id());
    } else {
        kprintf("APIC        : not available (no local APIC)\n");
    }

    pic_init();
    kprintf("PIC         : remapped to 0x20-0x2F, mask %p\n",
            (void *)(uintptr_t)pic_get_mask());

    pit_init(TIMER_FREQUENCY);
    kprintf("PIT         : channel 0, %u Hz (divisor %u, mode 3)\n",
            timer_frequency(),
            PIT_BASE_FREQUENCY / (timer_frequency() ? timer_frequency() : 1));

    /*
     * The terminal is set up before the keyboard can deliver anything: IRQ1
     * only queues a byte, and console_input_poll() needs a terminal whose line
     * discipline already has its default settings.
     */
    tty_init();

    ps2_init();
    if (!ps2_self_test()) {
        panic("PS/2 driver self-test failed");
    }
    kprintf("PS/2 test   : scancode translation and mouse packet decode OK\n");

    print_banner();
    print_boot_report();

    interrupts_enable();
    kprintf("Interrupts  : enabled\n");

    uint64_t start = timer_ticks();
    while (timer_ticks() - start < TIMER_TEST_TICKS) {
        __asm__ volatile("hlt");
    }
    uint64_t elapsed = timer_ticks() - start;

    kprintf("Timer ticks : %llu at %u Hz (%llu ms of measured uptime)\n",
            timer_ticks(), timer_frequency(), timer_uptime_ms());
    kprintf("Tick check  : %llu ticks observed (target %u) - IRQ0 active\n",
            elapsed, (unsigned)TIMER_TEST_TICKS);
    kprintf("Spurious IRQ: %llu\n", spurious_interrupt_count());
    kprintf("Input IRQs  : keyboard %llu, mouse %llu\n",
            ps2_keyboard_irqs(), ps2_mouse_irqs());

    /*
     * Networking comes up here, after interrupts, because the DHCP client
     * waits for a lease by polling the device on the timer. With no NIC the
     * stack reports that and stays idle; nothing else in the boot depends on
     * it.
     */
    if (net_init()) {
        /* A virtual cable may acquire carrier shortly after PCI setup. */
        uint64_t link_deadline = timer_ticks() + 100;
        while (!net_link_up() && timer_ticks() < link_deadline)
            __asm__ volatile("hlt");
    }
    if (net_link_up()) {
        /* Retry once if the virtual switch missed the first discovery. */
        for (unsigned attempt = 0; attempt < 2 && !net_dhcp_bound(); attempt++) {
            net_dhcp_start();
            uint64_t dhcp_deadline = timer_ticks() + 100;
            while (!net_dhcp_bound() && timer_ticks() < dhcp_deadline) {
                net_poll();
                if (!net_dhcp_bound()) __asm__ volatile("hlt");
            }
        }
        if (!net_dhcp_bound()) {
            kprintf("DHCP        : no lease before the timeout\n");
        }
        /*
         * With a lease in hand, exercise the real device end to end. Every
         * stage reports its own NETTEST verdict; nothing here can panic, so a
         * network-less or service-less environment still boots normally.
         */
        if (!live) net_runtime_test();
    }

    /*
     * Order matters: the FPU must be enabled before any user thread can run an
     * SSE instruction, and the clock calibrates itself against the tick
     * counter, so the PIT has to have been running for at least ten ticks.
     * Both are done here, after interrupts are on and before the first worker
     * thread exists, so no thread can observe a half-initialised unit.
     */
    fpu_init();
    clock_init();

    if (cmdline_contains("echos.selftest=exception")) {
        kprintf("SELFTEST    : writing to unmapped address 0x00000000dead0000\n");
        *(volatile uint64_t *)0x00000000dead0000ULL = 0;
        kprintf("SELFTEST    : FAILED - the write did not fault\n");
    }

    if (cmdline_contains("echos.selftest=input")) {
        ps2_set_trace(true);
        kprintf("SELFTEST    : input tracing enabled\n");
    }

    if (cmdline_contains("echos.selftest=vector48")) {
        kprintf("SELFTEST    : raising unexpected vector 48\n");
        __asm__ volatile("int $48");
        kprintf("SELFTEST    : FAILED - vector 48 returned instead of panicking\n");
    }

    kprintf("Kernel idle: interrupts enabled, timer running.\n");

    /*
     * The running context becomes thread 0 (the idle thread). It is not on the
     * ready queue until the first preemption puts it there, but it is never
     * put back incorrectly either: whenever it is switched away from it is
     * re-queued, so a worker that is running always implies the idle thread
     * can be resumed.
     */
    scheduler_init();
    if (live && cmdline_contains("echos.gnutest=1")) {
        const char *const probe[] = {"/BIN/PROBE.GNU"};
        const char *const firefox[] = {"/BIN/FIREFOX.GNU", "--version"};
        const char *const trace[] = {"LD_LIBRARY_PATH=/LIB", "LD_TRACE_LOADED_OBJECTS=1"};
        const struct process_spec tests[] = {
            {.path = probe[0], .name = "glibc", .argv = probe, .argc = 1},
            {.path = firefox[0], .name = "ld-trace", .argv = firefox, .argc = 2,
             .envp = trace, .envc = 2},
            {.path = firefox[0], .name = "firefox", .argv = firefox, .argc = 2}
        };
        uint64_t heap = heap_used_bytes(), files = fd_total_open_files();
        uint64_t faults = user_fault_count();
        uint64_t frames = vmm_user_frame_count(), spaces = vmm_user_space_count();
        uint64_t threads = thread_live_count(), pipes = pipe_live_count();
        for (unsigned i = 0; i < sizeof(tests) / sizeof(*tests); i++) {
            kprintf("GNU test %s starting\n", tests[i].name);
            uint64_t status = run_quietly(&tests[i]);
            if (user_fault_count() != faults) panic("GNU test faulted");
            if (heap_used_bytes() != heap || fd_total_open_files() != files ||
                vmm_user_frame_count() != frames || vmm_user_space_count() != spaces ||
                thread_live_count() != threads || pipe_live_count() != pipes ||
                process_live_count() || scheduler_blocked_count())
                panic("GNU test leaked resources");
            kprintf("GNU test %s status=%llu\n", tests[i].name, status);
        }
        kprintf("GNU tests finished\n");
        for (;;) __asm__ volatile("hlt");
    }
    if (live) {
        graphics_session();
        panic("Live desktop stopped");
    }

    /* Heap in use once the idle control block exists and before any worker
     * is created. Every thread stack allocated below must be returned to
     * this value once the workers have been reaped. */
    uint64_t heap_baseline = heap_used_bytes();

    thread_create("spinner0", spinner_thread, (void *)(uintptr_t)0);
    thread_create("spinner1", spinner_thread, (void *)(uintptr_t)1);
    thread_create("sleeper", sleeper_thread, NULL);

    kprintf("Scheduler : %llu threads created, %llu ready, %u-tick slice, "
            "preemptive\n",
            thread_count(), scheduler_ready_count(),
            (unsigned)SCHED_SLICE_TICKS);
    kprintf("Scheduler : idle thread waiting for the workers\n");

    while (thread_live_count() > 1) {
        /* Sleep until the next interrupt, then hand the CPU straight back:
         * an idle thread has no work to justify a full time slice. Console
         * input is assembled here, in thread context, never in IRQ1, and the
         * network device is polled from the same place. */
        console_input_poll();
        net_poll();
        __asm__ volatile("hlt");
        thread_yield();
    }

    kprintf("Scheduler : all threads finished, %llu created, %llu reaped, "
            "%llu ready\n",
            thread_count(), scheduler_reap_all(), scheduler_ready_count());

    /*
     * A thread stack is 8 KiB, so a thread that is not reaped shows up here as
     * thousands of bytes still in use. This check turns "reaping works" from a
     * claim in the docs into something the boot test can fail on.
     */
    if (heap_used_bytes() != heap_baseline) {
        panic("scheduler: finished thread stacks were not reclaimed");
    }
    kprintf("Scheduler : thread stacks reclaimed, heap back to %llu bytes\n",
            heap_baseline);

    /*
     * Milestone 8. The loader's own tests come first, before a process exists,
     * so a parser failure is a clean panic. The applications and the churn loop
     * then run the whole path from the disk: VFS, FAT32, ELF validation, page
     * tables, ring 3, syscalls, exit or fault, reap, reclaim.
     */
    elf_self_test();
    application_demo();
    isolation_demo();
    rejection_demo();
    churn_demo(heap_baseline);

    /*
     * Exact totals for the Milestone 8 workload, asserted at the point where
     * that workload ends so adding Milestone 9 programs cannot blur them:
     *   exit   16 = HELLO, ARGVTEST, FILETEST, PROCESS, 2 x SPINNER, 10 churn
     *   open    9 = FILETEST 3 + FAULTTEST 6
     *   read    3 = FILETEST's data read, its end-of-file read and the read
     *               back of the file it created
     *   close   3 = FILETEST closes /HELLO.TXT, the descriptor it wrote through
     *               and the one it read the created file back through
     *   getpid  7 = PROCESS 1 + FAULTTEST 6
     *   reject  4 = FILETEST's EBADF, ENOENT and post-unlink ENOENT + PROCESS's
     *               ENOSYS. FILETEST no longer probes a read-only volume, so its
     *               third refusal is now the reopened name that unlink removed --
     *               still three refusals, and a swallowed one still fails here.
     *
     * FILETEST's three opens are /HELLO.TXT, the scratch file it creates and the
     * same file reopened for the read-back; a refused open increments the reject
     * counter, not the open one.
     */
    if (syscall_exit_count() != 16 || syscall_open_count() != 9 ||
        syscall_read_count() != 3 || syscall_close_count() != 3 ||
        syscall_getpid_count() != 7 || syscall_reject_count() != 4) {
        kprintf("Syscalls    : observed %llu exit, %llu open, %llu read, "
                "%llu close, %llu getpid, %llu rejected\n",
                syscall_exit_count(), syscall_open_count(),
                syscall_read_count(), syscall_close_count(),
                syscall_getpid_count(), syscall_reject_count());
        panic("user: unexpected syscall counts");
    }
    if (user_fault_count() != 6 || process_kill_count() != 6) {
        panic("user: unexpected contained fault count");
    }
    if (process_count() != 22) {
        panic("user: unexpected process count");
    }

    kprintf("Scheduler : %llu threads created, %llu reaped, %llu ready after "
            "the Milestone 8 tests\n",
            thread_count(), scheduler_reap_all(), scheduler_ready_count());

    /*
     * Milestone 9. The lifecycle programs fork whole families, exec images,
     * block in wait, push 2000 bytes through 1024-byte pipes, sleep, enumerate
     * directories and orphan children; the shell then runs the same commands
     * the interactive test types. Every program is required to exit with the
     * status the test expects, and the churn repeats the allocating paths.
     */
    lifecycle_demo();
    lifecycle_churn_demo(heap_baseline);

    kprintf("Scheduler : %llu threads created, %llu reaped, %llu ready after "
            "the lifecycle tests\n",
            thread_count(), scheduler_reap_all(), scheduler_ready_count());

    /*
     * The counters that are the same on every boot come first, so the boot test
     * can assert the line verbatim; the ones that depend on scheduling (getticks
     * polling, and therefore the total and the write count) come last.
     */
    kprintf("Syscalls    : %llu exit, %llu open, %llu read, %llu close, %llu "
            "getpid, %llu rejected, %llu write, %llu total, %llu getticks\n",
            syscall_exit_count(), syscall_open_count(),
            syscall_read_count(), syscall_close_count(),
            syscall_getpid_count(), syscall_reject_count(),
            syscall_write_count(), syscall_count(), syscall_getticks_count());

    /*
     * Exact totals for the whole boot (Milestone 9 included):
     *   89 processes = the 22 above + 25 lifecycle programs + 15 shell
     *                  processes (13 -c runs, two of them forking a child)
     *                  + 27 churn programs (every one of them exited normally)
     *   83 exits     = 89 processes - the 6 killed by their own fault; a faulted
     *                  process never reaches SYS_EXIT, so the identity is
     *                  asserted directly below rather than trusted as a number
     *   15 opens     = the 9 above + PIPETEST's /HELLO.TXT in its dup2 test,
     *                  which runs once in the suite and three times in churn.
     *                  (FILETEST's write round trip added the two that the
     *                  Milestone 8 assertion above now expects.)
     * read, close, getpid, write and the rejected count are reported, not
     * asserted: they depend on how much data the pipe and file tests move, and
     * the Milestone 8 exact values were already checked above.
     */
    if (process_count() != 89) {
        panic("lifecycle: unexpected process count");
    }
    if (syscall_exit_count() + process_kill_count() != process_count()) {
        panic("lifecycle: a process neither exited nor faulted");
    }
    if (syscall_exit_count() != 83 || syscall_open_count() != 15) {
        panic("lifecycle: unexpected syscall counts");
    }
    if (user_fault_count() != 6 || process_kill_count() != 6) {
        panic("lifecycle: the lifecycle tests added a contained fault");
    }

    /*
     * Nothing above may leave a resource behind: a space, a frame, a kernel
     * heap block, a live process slot, a thread or an open file. These are the
     * same checks the churn loop makes, repeated here as the last word before
     * the kernel goes idle.
     */
    if (heap_used_bytes() != heap_baseline) {
        panic("user: finished processes leaked kernel heap");
    }
    if (vmm_user_space_count() != 0 || vmm_user_frame_count() != 0) {
        panic("user: address spaces outlived their processes");
    }
    if (process_live_count() != 0 || thread_live_count() != 1 ||
        fd_total_open_files() != 0) {
        panic("user: a process, thread or descriptor was not released");
    }
    if (pipe_live_count() != 0 || scheduler_blocked_count() != 0) {
        panic("lifecycle: a pipe buffer or blocked thread outlived its owner");
    }
    kprintf("User test   : %llu processes created, %llu reaped cleanly, %llu "
            "killed by their own fault, %llu refused\n",
            process_count(), process_count() - process_kill_count(),
            process_kill_count(),
            (uint64_t)5 + (uint64_t)REJECT_CHURN_RUNS +
                (uint64_t)LIFECYCLE_CHURN_RUNS * 3);
    kprintf("User test   : same virtual page in every space, separate frames, "
            "heap back to %llu bytes, 0 spaces, 0 frames, 0 open fds, 0 "
            "pipes, 0 blocked threads\n",
            heap_baseline);

    /*
     * Milestone 11. These tests run after the exact Milestone 8/9 totals have
     * been asserted, so their own processes and their two deliberate contained
     * faults cannot blur those numbers; they assert their own deltas instead.
     */
    m11_pmm_demo();
    m11_vmm_demo();
    m11_priority_demo();
    m11_sync_demo(heap_baseline);
    m11_heap_demo(heap_baseline);
    m11_userspace_demo(heap_baseline);

    if (pmm_double_free_count() != 0) {
        panic("m11: the allocator refused a release");
    }
    if (!pmm_audit(NULL, NULL, NULL)) {
        panic("m11: the allocator audit failed after the tests");
    }
    kprintf("Milestone 11: allocator, COW, priorities, sync, FPU and the user "
            "memory interface verified\n");

    shell_edge_demo();

    /*
     * `make test-shell` boots entry 5, which asks for an interactive session
     * instead of stopping here. Normal boots still idle with interrupts on.
     */
    if (cmdline_contains("echos.shell=1")) {
        interactive_shell();

        /*
         * Input accounting for the session that just ended. A byte typed on the
         * keyboard can only disappear in three places -- the PS/2 event queue,
         * the raw keyboard ring that bridges IRQ1 to thread context, or the
         * terminal's own queues -- and each of them counts what it discarded.
         * Printing all of them turns "a character went missing" from a guess
         * into a number the test log can be read against.
         */
        kprintf("Input stats : %llu bytes dropped by the terminal (%llu PS/2 "
                "events dropped), %llu line(s) completed, %llu byte(s) pending\n",
                console_input_dropped(), ps2_key_events_dropped(),
                console_input_lines(), console_input_pending());
    }

    /*
     * Entry 6 (`echos.desktop=1`): hand the framebuffer to the desktop
     * compositor instead of idling on the text console. Never returns, and
     * never runs on a normal boot, so the boot tests are unaffected.
     */
    /*
     * Entry 7 (`echos.gfx=1`): the Milestone 20 graphics session. The kernel
     * only starts and supervises the user-space graphics server; the desktop,
     * the window manager and every application are ordinary ring 3 programs
     * from here on. The older kernel-space desktop remains entry 6 as the
     * reference implementation and the recovery environment.
     */
    if (cmdline_contains("echos.gfx=1")) {
        graphics_session();
    }

    if (cmdline_contains("echos.desktop=1")) {
        desktop_run();
    }

    kprintf("Kernel idle: scheduler complete, timer running.\n");
    for (;;) {
        /* Still consume typed input and reap anything that finishes. */
        console_input_poll();
        __asm__ volatile("hlt");
        thread_yield();
        scheduler_reap_all();
    }
}
