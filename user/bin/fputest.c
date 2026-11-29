/*
 * FPUTEST.ELF — per-process FPU/SSE state (Milestone 11).
 *
 * This is the one user program built with SSE enabled: the kernel saves and
 * restores a complete FXSAVE area on every context switch, so user code may
 * keep live XMM values across calls and across preemption. The program:
 *
 *   1. does real double-precision arithmetic and checks the result;
 *   2. changes its MXCSR rounding mode, forks, and proves the child does not
 *      see the parent's control word and the parent does not see the child's;
 *   3. runs two children with different rounding modes concurrently so the
 *      scheduler switches between live FPU states mid-calculation.
 *
 * A child that inherits the parent's MXCSR would report the wrong control
 * word; a kernel that did not restore state per thread would eventually let a
 * sibling's rounding mode leak into a running calculation.
 */
#include <echos/runtime.h>
#include <echos/string.h>
#include <echos/unistd.h>

#define MXCSR_DEFAULT 0x1F80u /* all exceptions masked, round to nearest */
#define MXCSR_TRUNCATE 0x7F80u
#define MXCSR_DOWN 0x3F80u
/*
 * Bits 5:0 are the sticky exception flags, which ordinary arithmetic is
 * allowed to set (adding 1/7 nine thousand times raises the precision flag).
 * They are status, not state that a context switch must preserve, so every
 * comparison below masks them off and looks only at the control field.
 */
#define MXCSR_CONTROL 0xFFC0u

static int fail(const char *message) {
    printf("FPUTEST: FAILED - %s\n", message);
    return 1;
}

static uint32_t read_mxcsr(void) {
    uint32_t value;
    __asm__ volatile("stmxcsr %0" : "=m"(value));
    return value;
}

static void write_mxcsr(uint32_t value) {
    __asm__ volatile("ldmxcsr %0" : : "m"(value));
}

/* A calculation the compiler cannot fold into a constant. */
static double accumulate(double step, int count) {
    double total = 0.0;
    for (int i = 0; i < count; i++) {
        total += step;
    }
    return total;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;

    printf("FPUTEST: start pid %u, mxcsr ", (unsigned)getpid());
    print_hex(read_mxcsr());
    print("\n");

    double sum = accumulate(1.0 / 3.0, 3000);
    double expected = 1000.0;
    double error = sum - expected;
    if (error < 0.0) {
        error = -error;
    }
    if (error > 1e-9) {
        return fail("double-precision accumulation is wrong");
    }
    {
        union {
            double value;
            uint64_t bits;
        } total = {.value = sum}, delta = {.value = error};
        printf("FPUTEST: 3000 x 1/3 = ");
        print_hex(total.bits);
        printf(" (error ");
        print_hex(delta.bits);
        printf(")\n");
    }

    /* Live SSE registers must survive a syscall and a preemption. */
    volatile double live = 1.5;
    for (int i = 0; i < 4; i++) {
        live = live * 1.5 + 0.25;
        yield();
    }
    if (live != 9.625) {
        return fail("live SSE state was corrupted across a context switch");
    }
    {
        union {
            double value;
            uint64_t bits;
        } kept = {.value = live};
        printf("FPUTEST: live SSE value survived 4 yields: ");
        print_hex(kept.bits);
        printf("\n");
    }

    /* ---- MXCSR isolation across fork ------------------------------------ */

    write_mxcsr(MXCSR_TRUNCATE);
    if ((read_mxcsr() & MXCSR_CONTROL) != MXCSR_TRUNCATE) {
        return fail("the parent could not set its own MXCSR");
    }

    int child = fork();
    if (child < 0) {
        return fail("fork failed");
    }
    if (child == 0) {
        /*
         * A freshly forked address space starts from the documented default
         * FPU state rather than inheriting the parent's control word: the
         * kernel does not copy live FPU registers into a new thread. What
         * matters for isolation is that whatever the child sets stays here.
         */
        if ((read_mxcsr() & MXCSR_CONTROL) != MXCSR_DEFAULT) {
            return fail("the child inherited the parent's MXCSR");
        }
        write_mxcsr(MXCSR_DOWN);
        for (int i = 0; i < 20; i++) {
            yield();
        }
        if ((read_mxcsr() & MXCSR_CONTROL) != MXCSR_DOWN) {
            return fail("the child's MXCSR was overwritten by another thread");
        }
        return 55;
    }

    uint64_t status = 0;
    if (waitpid(child, &status) != child || status != 55) {
        return fail("the MXCSR child did not report its status");
    }
    if ((read_mxcsr() & MXCSR_CONTROL) != MXCSR_TRUNCATE) {
        return fail("the child's MXCSR leaked into the parent");
    }
    printf("FPUTEST: parent and child MXCSR values stayed separate\n");

    /* ---- two live, differently-rounded children at once ----------------- */

    write_mxcsr(MXCSR_DEFAULT);
    int first = fork();
    if (first < 0) {
        return fail("fork failed for the rounding child");
    }
    if (first == 0) {
        write_mxcsr(MXCSR_TRUNCATE);
        double total = accumulate(1.0 / 7.0, 7000);
        for (int i = 0; i < 50; i++) {
            yield();
        }
        if (total < 999.999 || total > 1000.001) {
            return fail("the truncating child's sum is wrong");
        }
        if ((read_mxcsr() & MXCSR_CONTROL) != MXCSR_TRUNCATE) {
            return fail("the truncating child lost its rounding mode");
        }
        return 66;
    }

    int second = fork();
    if (second < 0) {
        return fail("fork failed for the second rounding child");
    }
    if (second == 0) {
        write_mxcsr(MXCSR_DOWN);
        double total = accumulate(1.0 / 9.0, 9000);
        for (int i = 0; i < 50; i++) {
            yield();
        }
        if (total < 999.999 || total > 1000.001) {
            return fail("the rounding-down child's sum is wrong");
        }
        if ((read_mxcsr() & MXCSR_CONTROL) != MXCSR_DOWN) {
            return fail("the rounding-down child lost its rounding mode");
        }
        return 67;
    }

    status = 0;
    if (waitpid(first, &status) != first || status != 66) {
        return fail("the truncating child did not report its status");
    }
    status = 0;
    if (waitpid(second, &status) != second || status != 67) {
        return fail("the rounding-down child did not report its status");
    }

    if (read_mxcsr() != MXCSR_DEFAULT) {
        return fail("the parent's MXCSR changed while the children ran");
    }
    printf("FPUTEST: concurrent children kept their own rounding modes\n");
    printf("FPUTEST: OK\n");
    return 0;
}
