/*
 * EchOS — Global Descriptor Table and 64-bit Task State Segment.
 *
 * Limine enters the kernel with its own flat GDT and no TSS. We install our
 * own descriptors so the kernel owns CS/DS/SS, so a TSS exists for the
 * double-fault IST stack, and so user segments are ready for Milestone 7.
 */

#include <echos/gdt.h>
#include <echos/types.h>
#include <echos/kprintf.h>
#include <echos/panic.h>

#define GDT_ENTRY_COUNT 7

/* Access byte flags */
#define GDT_PRESENT        0x80
#define GDT_DPL0           0x00
#define GDT_DPL3           0x60
#define GDT_CODE_DATA      0x10
#define GDT_EXECUTABLE     0x08
#define GDT_READ_WRITE     0x02
#define GDT_ACCESSED       0x01
#define GDT_TSS_TYPE       0x09  /* 64-bit available TSS */

/* Granularity flags */
#define GDT_GRANULARITY_4K 0x80
#define GDT_LONG_MODE      0x20

struct gdt_entry {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  flags_limit_high;
    uint8_t  base_high;
} __attribute__((packed));

struct gdt_descriptor {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

/* 64-bit TSS: 104 bytes, IST1 backs the double-fault handler. */
struct tss {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __attribute__((packed));

static uint64_t gdt[GDT_ENTRY_COUNT];
struct tss tss;
_Static_assert(__builtin_offsetof(struct tss, rsp0) == 4, "SYSCALL stack offset");

extern void linux_entry(void);

static void set_msr(uint32_t index, uint64_t value) {
    __asm__ volatile("wrmsr" :: "c"(index), "a"((uint32_t)value),
                     "d"((uint32_t)(value >> 32)) : "memory");
}

static void init_linux_entry(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xc0000080));
    set_msr(0xc0000081, (uint64_t)GDT_KERNEL_CODE << 32); /* STAR */
    set_msr(0xc0000082, (uint64_t)linux_entry);           /* LSTAR */
    set_msr(0xc0000084, 0x47700); /* clear TF, IF, DF, IOPL, NT, AC */
    set_msr(0xc0000080, ((uint64_t)hi << 32) | lo | 1); /* EFER.SCE */
}

/* Dedicated double-fault stack, and the stack used after a ring change. */
static uint8_t double_fault_stack[16384] __attribute__((aligned(16)));
static uint8_t privilege_stack[16384] __attribute__((aligned(16)));

static void gdt_set_entry(unsigned index, uint32_t base, uint32_t limit,
                          uint8_t access, uint8_t flags) {
    struct gdt_entry *entry = (struct gdt_entry *)&gdt[index];

    entry->limit_low        = (uint16_t)(limit & 0xFFFF);
    entry->base_low         = (uint16_t)(base & 0xFFFF);
    entry->base_mid         = (uint8_t)((base >> 16) & 0xFF);
    entry->access           = access;
    entry->flags_limit_high = (uint8_t)(((limit >> 16) & 0x0F) | (flags & 0xF0));
    entry->base_high        = (uint8_t)((base >> 24) & 0xFF);
}

/*
 * Reload CS with the kernel code selector. In 64-bit mode the only reliable
 * way is a far return, so push the selector and the return address.
 */
static void gdt_reload_cs(void) {
    __asm__ volatile(
        "pushq %[selector]\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n\t"
        "1:\n\t"
        :
        : [selector] "i"(GDT_KERNEL_CODE)
        : "rax", "memory");
}

static void gdt_reload_data_segments(void) {
    __asm__ volatile(
        "movw %[selector], %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "movw %%ax, %%ss\n\t"
        "movw %%ax, %%fs\n\t"
        "movw %%ax, %%gs\n\t"
        :
        : [selector] "i"(GDT_KERNEL_DATA)
        : "rax", "memory");
}

void gdt_init(void) {
    uint64_t tss_base = (uint64_t)&tss;

    gdt_set_entry(0, 0, 0, 0, 0); /* null descriptor */

    gdt_set_entry(1, 0, 0xFFFFF,
                  GDT_PRESENT | GDT_DPL0 | GDT_CODE_DATA | GDT_EXECUTABLE | GDT_READ_WRITE,
                  GDT_GRANULARITY_4K | GDT_LONG_MODE);           /* kernel code */
    gdt_set_entry(2, 0, 0xFFFFF,
                  GDT_PRESENT | GDT_DPL0 | GDT_CODE_DATA | GDT_READ_WRITE,
                  GDT_GRANULARITY_4K | GDT_LONG_MODE);           /* kernel data */
    gdt_set_entry(3, 0, 0xFFFFF,
                  GDT_PRESENT | GDT_DPL3 | GDT_CODE_DATA | GDT_READ_WRITE,
                  GDT_GRANULARITY_4K | GDT_LONG_MODE);           /* user data */
    gdt_set_entry(4, 0, 0xFFFFF,
                  GDT_PRESENT | GDT_DPL3 | GDT_CODE_DATA | GDT_EXECUTABLE | GDT_READ_WRITE,
                  GDT_GRANULARITY_4K | GDT_LONG_MODE);           /* user code */

    /* Clear the TSS. */
    for (uint64_t i = 0; i < sizeof(tss); i++) {
        ((uint8_t *)&tss)[i] = 0;
    }

    tss.rsp0      = (uint64_t)(privilege_stack + sizeof(privilege_stack));
    tss.ist[0]    = (uint64_t)(double_fault_stack + sizeof(double_fault_stack));
    tss.iomap_base = (uint16_t)sizeof(tss); /* no I/O permission bitmap */

    /* Two descriptors: base, limit, type, then the high 32 bits of the base. */
    gdt_set_entry(5, (uint32_t)tss_base, (uint32_t)(sizeof(tss) - 1),
                  GDT_PRESENT | GDT_TSS_TYPE, 0x00);
    gdt[6] = tss_base >> 32;

    struct gdt_descriptor descriptor = {
        .limit = (uint16_t)(sizeof(gdt) - 1),
        .base  = (uint64_t)&gdt[0],
    };

    __asm__ volatile("lgdt %0" : : "m"(descriptor) : "memory");
    gdt_reload_cs();
    gdt_reload_data_segments();
    init_linux_entry();
    __asm__ volatile("ltr %0" : : "rm"((uint16_t)GDT_TSS));
}

void tss_set_kernel_stack(uint64_t rsp0) {
    tss.rsp0 = rsp0;
}

void tss_reset_kernel_stack(void) {
    tss.rsp0 = (uint64_t)(privilege_stack + sizeof(privilege_stack));
}

uint64_t tss_kernel_stack(void) {
    return tss.rsp0;
}

uint64_t tss_double_fault_stack(void) {
    return tss.ist[0];
}

void gdt_set_fs_base(uint64_t base) {
    set_msr(0xc0000100, base); /* IA32_FS_BASE */
}
