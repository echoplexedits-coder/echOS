#ifndef ECHOS_FIBER_H
#define ECHOS_FIBER_H
#include <echos/types.h>

/* Single-process cooperative threads. The caller owns each stack and
 * resumes workers from the main thread until fiber_resume returns false. */
struct fiber {
    uintptr_t *sp;
    void (*run)(void *);
    void *argument;
    bool done;
};
bool fiber_init(struct fiber *f, void *stack, size_t size,
                void (*run)(void *), void *argument);
bool fiber_resume(struct fiber *f);
void fiber_yield(void);
#endif
