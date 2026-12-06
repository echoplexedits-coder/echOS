/*
 * EchOS — Interrupt Descriptor Table and interrupt dispatch.
 *
 * 256 gates are installed: vectors 0-31 are CPU exceptions, 32-47 are the
 * remapped hardware IRQs, 48-254 have their own reporting stubs (nothing is
 * routed there, so entering one is a bug and panics) and 255 is the local
 * APIC's spurious vector, which is counted but not treated as a fault.
 * Vector 8 (double fault) runs on IST1 so a corrupted kernel stack cannot
 * turn a double fault into a silent triple fault.
 */

#include <echos/idt.h>
#include <echos/types.h>
#include <echos/kprintf.h>
#include <echos/panic.h>
#include <echos/gdt.h>
#include <echos/pic.h>
#include <echos/pit.h>
#include <echos/ps2.h>
#include <echos/scheduler.h>
#include <echos/apic.h>
#include <echos/syscall.h>
#include <echos/thread.h>
#include <echos/process.h>
#include <echos/signal.h>

#define IDT_PRESENT         0x80
#define IDT_GATE_INTERRUPT  0x0E
#define IDT_IST_DOUBLE_FAULT 1

struct idt_entry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t zero;
} __attribute__((packed));

struct idt_descriptor {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

extern uint64_t isr_stub_table[IDT_VECTORS];

static struct idt_entry idt[IDT_VECTORS];
static volatile uint64_t spurious_interrupts;
static volatile uint64_t user_faults;

static const char *const exception_names[IDT_EXCEPTIONS] = {
    "Divide-by-zero",
    "Debug",
    "Non-maskable interrupt",
    "Breakpoint",
    "Overflow",
    "Bound range exceeded",
    "Invalid opcode",
    "Device not available",
    "Double fault",
    "Coprocessor segment overrun",
    "Invalid TSS",
    "Segment not present",
    "Stack-segment fault",
    "General protection fault",
    "Page fault",
    "Reserved",
    "x87 floating-point exception",
    "Alignment check",
    "Machine check",
    "SIMD floating-point exception",
    "Virtualization exception",
    "Control protection exception",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Hypervisor injection exception",
    "VMM communication exception",
    "Security exception",
    "Reserved",
};

static void idt_set_gate(uint8_t vector, uint64_t handler, uint8_t ist, uint8_t dpl) {
    struct idt_entry *entry = &idt[vector];

    entry->offset_low  = (uint16_t)(handler & 0xFFFF);
    entry->selector    = GDT_KERNEL_CODE;
    entry->ist         = (uint8_t)(ist & 0x07);
    entry->type_attr   = (uint8_t)(IDT_PRESENT | IDT_GATE_INTERRUPT | (uint8_t)(dpl << 5));
    entry->offset_mid  = (uint16_t)((handler >> 16) & 0xFFFF);
    entry->offset_high = (uint32_t)(handler >> 32);
    entry->zero        = 0;
}

void idt_init(void) {
    for (uint32_t vector = 0; vector < IDT_VECTORS; vector++) {
        uint8_t ist = (vector == 8) ? IDT_IST_DOUBLE_FAULT : 0;
        idt_set_gate((uint8_t)vector, isr_stub_table[vector], ist, 0);
    }

    /*
     * Vector 0x80 is the only gate ring 3 may reach. Every other vector keeps
     * DPL 0, so a user `int` on anything else is a #GP rather than a way into
     * a kernel entry point that was never designed to be called from user
     * mode.
     */
    idt_set_gate(SYS_SYSCALL_VECTOR, isr_stub_table[SYS_SYSCALL_VECTOR], 0, 3);
    syscall_init();

    struct idt_descriptor descriptor = {
        .limit = (uint16_t)(sizeof(idt) - 1),
        .base  = (uint64_t)&idt[0],
    };

    __asm__ volatile("lidt %0" : : "m"(descriptor) : "memory");
}

void interrupts_enable(void) {
    __asm__ volatile("sti" : : : "memory");
}

/*
 * Exceptions that ring 3 can raise by itself, and that are therefore contained
 * to the process that raised them. Everything else -- NMI, double fault,
 * machine check, the virtualization and reserved vectors -- takes the kernel
 * down even when it arrives with CPL 3: those say the machine or the kernel's
 * own stack is in an unknown state, not that one process overstepped.
 */
static bool exception_kills_process(uint64_t vector) {
    switch (vector) {
        case 0:  /* divide error */
        case 1:  /* debug */
        case 3:  /* breakpoint */
        case 4:  /* overflow */
        case 5:  /* bound range exceeded */
        case 6:  /* invalid opcode */
        case 7:  /* device not available */
        case 10: /* invalid TSS */
        case 11: /* segment not present */
        case 12: /* stack-segment fault */
        case 13: /* general protection fault */
        case 14: /* page fault */
        case 16: /* x87 floating-point exception */
        case 17: /* alignment check */
        case 19: /* SIMD floating-point exception */
        case 21: /* control protection exception */
            return true;
        default:
            return false;
    }
}

static void handle_exception(struct interrupt_frame *frame) {
    const char *name = (frame->vector < IDT_EXCEPTIONS)
                           ? exception_names[frame->vector]
                           : "Unknown exception";
    bool from_user = (frame->cs & 3) != 0;

    /*
     * Before treating a user page fault as a fault, give the process a chance
     * to turn it into a normal event: a copy-on-write store (the page is
     * present, read-only and marked COW) or the first touch of a lazy mmap
     * page. Neither prints anything or counts as a fault -- a program doing
     * ordinary work should not spam the log -- and both return straight to the
     * faulting instruction through the iretq frame, which the CPU retries.
     */
    if (from_user && frame->vector == 14) {
        uint64_t cr2;
        __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
        struct thread *faulting = thread_current();
        if (faulting != NULL && faulting->owner != NULL &&
            process_handle_fault(faulting->owner, frame->error, cr2)) {
            /* The interrupted instruction is retried; a signal recorded in the
             * meantime is taken before it resumes ring 3. */
            signal_deliver_pending(frame);
            return;
        }
    }

    kprintf("\nEXCEPTION %llu: %s\n", frame->vector, name);
    kprintf("  error=%p rip=%p cs=%p rflags=%p rsp=%p\n",
            (void *)frame->error, (void *)frame->rip, (void *)frame->cs,
            (void *)frame->rflags, (void *)frame->rsp);
    kprintf("  from %s mode\n", from_user ? "user" : "kernel");

    if (frame->vector == 14) {
        uint64_t cr2;
        __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
        kprintf("  cr2=%p (faulting address)\n", (void *)cr2);
        kprintf("  page %s, %s mode\n",
                (frame->error & 0x1) ? "protection violation" : "not present",
                (frame->error & 0x4) ? "user" : "kernel");
    }
    if (frame->vector == 8) {
        kprintf("  double fault: running on IST1 stack %p\n",
                (void *)frame->rsp);
    }

    /*
     * A fault caused by ring 3 is the process's problem, not the machine's.
     * The thread is marked dead here; the scheduler reclaims its kernel stack,
     * its address space and its process slot from another thread, exactly as
     * for a normal exit. This runs with IF clear, on the dying thread's own
     * kernel stack, and never returns to the iretq that would go back to ring
     * 3 -- so the abandoned frame is harmless.
     */
    if (from_user && exception_kills_process(frame->vector)) {
        struct thread *self = thread_current();
        if (self == NULL || self->space == 0 || self->stack_base == NULL) {
            panic("user exception taken outside a user thread");
        }

        user_faults++;
        /*
         * The process records the vector and the final status before the
         * thread dies, so a faulted process reports "killed by exception 14"
         * instead of looking like it exited with an arbitrary code. This is the
         * same slot process_release() later frees.
         */
        if (self->owner != NULL) {
            process_note_fault(self->owner, frame->vector);
        }
        kprintf("User fault  : thread \"%s\" killed by %s at rip %p, "
                "kernel continuing\n",
                (self->name != NULL) ? self->name : "?", name,
                (void *)frame->rip);
        thread_exit(); /* marks the thread dead and never returns */
        panic("user exception handler returned");
    }

    panic("unhandled CPU exception");
}

void interrupt_dispatch(struct interrupt_frame *frame) {
    if (frame->vector < IDT_EXCEPTIONS) {
        handle_exception(frame);
        return;
    }

    if (frame->vector >= IDT_IRQ_BASE &&
        frame->vector < IDT_IRQ_BASE + IDT_IRQ_COUNT) {
        uint8_t irq = (uint8_t)(frame->vector - IDT_IRQ_BASE);

        if (irq == 0) {
            timer_tick();
            scheduler_tick();
        } else if (irq == 1) {
            ps2_keyboard_irq();
        } else if (irq == 12) {
            ps2_mouse_irq();
        }
        pic_send_eoi(irq);
        apic_send_eoi();

        /*
         * Preempt only after the EOI: the switch can hand the CPU to another
         * thread for many ticks, and the interrupt controller must be free to
         * deliver the next timer tick while this one is not scheduled.
         * scheduler_preempt() returns immediately unless the slice is used up
         * or a wake asked for a switch.
         *
         * The keyboard and mouse interrupts are switch points too: their driver
         * wakes the graphics server when it queues an event, and the running
         * thread should not keep the CPU for the rest of its slice before the
         * server can read it. A key press with nobody waiting changes nothing.
         */
        if (irq == 0 || irq == 1 || irq == 12) {
            scheduler_preempt();
        }
        if (irq == 0) {
            /*
             * A timer tick is the only interrupt a busy ring-3 thread takes, so
             * this is where a signal sent to it is finally delivered. If the
             * switch above moved the CPU to another thread and back again, this
             * frame is still the interrupted context of the thread that is now
             * running, which is exactly what delivery needs.
             */
            if ((frame->cs & 3) != 0) {
                signal_deliver_pending(frame);
            }
        }
        return;
    }

    /* The syscall gate. IF is already clear (interrupt gate). */
    if (frame->vector == SYS_SYSCALL_VECTOR) {
        syscall_dispatch(frame);
        return;
    }

    /*
     * Vector 0xFF is the local APIC's spurious vector: the conventional
     * response is to return without sending an EOI.
     */
    if (frame->vector == 0xFF) {
        spurious_interrupts++;
        return;
    }

    kprintf("\nUnexpected interrupt vector %llu (rip=%p)\n",
            frame->vector, (void *)frame->rip);
    panic("unexpected interrupt");
}

uint64_t spurious_interrupt_count(void) {
    return spurious_interrupts;
}

uint64_t user_fault_count(void) {
    return user_faults;
}
