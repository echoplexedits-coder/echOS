/*
 * EchOS — x87/SSE control and per-thread state switching.
 *
 * See <echos/fpu.h> for the policy. This file is the mechanism: detect what
 * the CPU actually has, enable only that, and move the 512-byte FXSAVE image
 * around on context switches.
 *
 * CR0.TS is never set, so there is no lazy state and no #NM to handle: the
 * state in the registers always belongs to the current thread, because the
 * scheduler put it there.
 */

#include <echos/fpu.h>
#include <echos/thread.h>
#include <echos/kprintf.h>
#include <echos/types.h>

#define CR0_MP (1ULL << 1)
#define CR0_EM (1ULL << 2)
#define CR0_TS (1ULL << 3)
#define CR4_OSFXSR     (1ULL << 9)
#define CR4_OSXMMEXCPT (1ULL << 10)

#define MXCSR_DEFAULT 0x1F80u

static bool available;
static bool has_fxsr;
static bool has_sse;
static bool has_sse2;
static uint64_t saves;
static uint64_t restores;
static uint64_t fpu_mismatches;

static void cpuid(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c,
                  uint32_t *d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                             : "a"(leaf), "c"(0));
}

static uint64_t read_cr0(void) {
    uint64_t value;
    __asm__ volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}

static void write_cr0(uint64_t value) {
    __asm__ volatile("mov %0, %%cr0" : : "r"(value) : "memory");
}

static uint64_t read_cr4(void) {
    uint64_t value;
    __asm__ volatile("mov %%cr4, %0" : "=r"(value));
    return value;
}

static void write_cr4(uint64_t value) {
    __asm__ volatile("mov %0, %%cr4" : : "r"(value) : "memory");
}

void fpu_init(void) {
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);

    has_fxsr = (d & (1u << 24)) != 0;
    has_sse = (d & (1u << 25)) != 0;
    has_sse2 = (d & (1u << 26)) != 0;

    /*
     * SSE without FXSR cannot be context switched with FXSAVE, and SSE without
     * OSFXSR enabled faults every SSE instruction. Treat the whole path as
     * unavailable unless the complete set is there; user code that needs
     * floating point then gets a clear refusal instead of a fault storm.
     */
    if (!has_fxsr || !has_sse || !has_sse2) {
        available = false;
        kprintf("FPU         : unavailable (fxsr=%s sse=%s sse2=%s), "
                "floating point left disabled\n",
                has_fxsr ? "yes" : "no", has_sse ? "yes" : "no",
                has_sse2 ? "yes" : "no");
        return;
    }

    uint64_t cr0 = read_cr0();
    cr0 &= ~(CR0_EM | CR0_TS); /* no emulation, no lazy switching */
    cr0 |= CR0_MP;
    write_cr0(cr0);

    uint64_t cr4 = read_cr4();
    cr4 |= CR4_OSFXSR | CR4_OSXMMEXCPT; /* save SSE state, take SIMD faults */
    write_cr4(cr4);

    __asm__ volatile("fninit" : : : "memory");
    uint32_t mxcsr = MXCSR_DEFAULT;
    __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));

    available = true;
    kprintf("FPU         : x87+SSE+SSE2 enabled, eager FXSAVE per context "
            "switch (512 bytes)\n");
}

bool fpu_available(void) {
    return available;
}

bool fpu_has_sse(void) {
    return has_sse;
}

bool fpu_has_sse2(void) {
    return has_sse2;
}

void fpu_save(struct thread *thread) {
    if (!available || thread == NULL) {
        return;
    }
    uint8_t *state = thread->fpu_state;
    __asm__ volatile("fxsave (%0)" : : "r"(state) : "memory");
    thread->fpu_valid = true;
    saves++;
}

void fpu_restore(struct thread *thread) {
    if (!available || thread == NULL) {
        return;
    }
    if (!thread->fpu_valid) {
        fpu_reset_current();
        return;
    }
    const uint8_t *state = thread->fpu_state;
    __asm__ volatile("fxrstor (%0)" : : "r"(state) : "memory");
    /*
     * Verify the control word the restore was supposed to install. A mismatch
     * here would mean the CPU ignored part of the image (or the image was
     * written at the wrong offset), which is exactly the leak this subsystem
     * exists to prevent; make it visible instead of letting a user program
     * observe it first.
     */
    uint32_t installed;
    __asm__ volatile("stmxcsr %0" : "=m"(installed));
    uint32_t expected;
    __builtin_memcpy(&expected, state + 24, sizeof(expected));
    if (installed != expected && fpu_mismatches < 4) {
        kprintf("FPU error   : MXCSR restore installed 0x%x, image had "
                "0x%x (thread \"%s\")\n",
                installed, expected, thread->name != NULL ? thread->name : "?");
    }
    if (installed != expected) {
        fpu_mismatches++;
    }
    restores++;
}

void fpu_reset_current(void) {
    if (!available) {
        return;
    }
    __asm__ volatile("fninit" : : : "memory");
    uint32_t mxcsr = MXCSR_DEFAULT;
    __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));
}

/* Diagnostics surfaced by SYS_MEMSTATS/ps: the save count equals the number of
 * context switches once both threads are user processes, which is one way the
 * boot test can show the switch really moves the state. */
uint64_t fpu_save_count(void) {
    return saves;
}

uint64_t fpu_restore_count(void) {
    return restores;
}
