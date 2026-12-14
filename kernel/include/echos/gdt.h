/* EchOS — Global Descriptor Table and Task State Segment */
#ifndef ECHOS_GDT_H
#define ECHOS_GDT_H

#include <echos/types.h>

#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_DATA   0x18
#define GDT_USER_CODE   0x20
#define GDT_TSS         0x28

/* Selectors as loaded into CS/SS for ring 3 (DPL 3 in the low two bits).
 * kernel/proc/entry.S hardcodes 0x23 and 0x1B; process.c asserts they match. */
#define GDT_USER_CODE_SEL (GDT_USER_CODE | 3) /* 0x23 */
#define GDT_USER_DATA_SEL (GDT_USER_DATA | 3) /* 0x1B */

/* Install the GDT, clear all data segments and load the TSS. */
void gdt_init(void);
void gdt_set_fs_base(uint64_t base);

/*
 * Set RSP0, the stack the CPU switches to on a ring 3 -> ring 0 transition.
 * The scheduler points this at the running thread's own kernel stack.
 */
void tss_set_kernel_stack(uint64_t rsp0);

/* Point RSP0 back at the boot-time privilege stack (used by the idle thread). */
void tss_reset_kernel_stack(void);

/* Stack the CPU switches to on a ring 3 -> ring 0 transition. */
uint64_t tss_kernel_stack(void);

/* Top of the dedicated double-fault stack (IST1). */
uint64_t tss_double_fault_stack(void);

#endif /* ECHOS_GDT_H */
