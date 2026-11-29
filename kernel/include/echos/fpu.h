/* EchOS — floating-point and SIMD state (Milestone 11) */
#ifndef ECHOS_FPU_H
#define ECHOS_FPU_H

#include <echos/types.h>

struct thread;

/*
 * FPU/SSE strategy: eager save and restore.
 *
 * Every context switch FXSAVEs the outgoing thread's state into its own
 * control block and FXRSTORs the incoming thread's state, or starts the
 * incoming thread from a defined default (fninit plus MXCSR 0x1F80) the first
 * time it runs. There is no lazy switching: CR0.TS is never set, so an SSE
 * instruction in ring 3 never raises #NM and the kernel never has to track
 * "who owns the FPU right now". The cost is 512 bytes per switch, which is
 * nothing on a single-CPU machine with a handful of threads, and the benefit is
 * that the isolation argument is one sentence long instead of a state machine.
 *
 * What is supported: x87 FPU, SSE and SSE2, detected through CPUID before any
 * of it is enabled. AVX/XSAVE, AVX-512 and AMX are deliberately not used: the
 * kernel only enables what it can save and restore completely, and enabling
 * XSAVE state this kernel does not manage would be exactly the leak the
 * milestone forbids. The CPU's other extended state therefore stays at its
 * reset value and is never touched by user code this kernel runs.
 */

/* Detect and enable x87/SSE if the CPU has them. Safe to call once at boot. */
void fpu_init(void);

/* True when the FPU/SSE path is active; false means user code must not use
 * floating point (and the kernel never enabled the instructions). */
bool fpu_available(void);

/* Save the current CPU's FPU state into `thread`, or restore `thread`'s.
 * Both are no-ops when fpu_init() found no usable unit. */
void fpu_save(struct thread *thread);
void fpu_restore(struct thread *thread);

/* Put the live FPU into the documented default state (x87 reset, MXCSR
 * 0x1F80: round-to-nearest, all exceptions masked). */
void fpu_reset_current(void);

/* CPUID feature bits as detected, for diagnostics. */
bool fpu_has_sse(void);
bool fpu_has_sse2(void);

/* FXSAVE/FXRSTOR operations performed since boot, for diagnostics. */
uint64_t fpu_save_count(void);
uint64_t fpu_restore_count(void);

#endif /* ECHOS_FPU_H */
