/* EchOS — Interrupt Descriptor Table */
#ifndef ECHOS_IDT_H
#define ECHOS_IDT_H

#include <echos/types.h>

#define IDT_VECTORS      256
#define IDT_EXCEPTIONS   32
#define IDT_IRQ_BASE     32
#define IDT_IRQ_COUNT    16

/*
 * Register state pushed by the assembly stubs, in increasing address order.
 * `vector` and `error` are always present; the CPU pushes the error code for
 * some exceptions, and the stub supplies a zero for the rest.
 */
struct interrupt_frame {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector;
    uint64_t error;
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
};

/* Build the IDT, install exception + IRQ gates and load it. */
void idt_init(void);

/* Enable maskable interrupts (STI). */
void interrupts_enable(void);

/* C entry point called by the assembly stubs. */
void interrupt_dispatch(struct interrupt_frame *frame);

/* Local APIC spurious interrupts observed so far (vector 0xFF). */
uint64_t spurious_interrupt_count(void);

/*
 * Ring 3 exceptions that were contained by killing the offending process.
 * Asynchronous and machine-level exceptions still panic the kernel.
 */
uint64_t user_fault_count(void);

#endif /* ECHOS_IDT_H */
