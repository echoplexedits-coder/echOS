#include <echos/fiber.h>

extern void fiber_switch(uintptr_t **save, uintptr_t *next);
static struct fiber *current;
static uintptr_t *scheduler;

void fiber_yield(void) {
    if (current) fiber_switch(&current->sp, scheduler);
}

static void start(void) {
    current->run(current->argument);
    current->done = true;
    fiber_yield();
    __builtin_trap();
}

bool fiber_init(struct fiber *f, void *stack, size_t size,
                void (*run)(void *), void *argument) {
    if (!stack || size < 4096 || !run || !f || current) return false;
    uintptr_t *sp = (void *)(((uintptr_t)stack + size) & ~(uintptr_t)15);
    sp -= 8; /* six registers, return address and ABI alignment */
    for (int i = 0; i < 6; i++) sp[i] = 0;
    sp[6] = (uintptr_t)start;
    *f = (struct fiber){sp, run, argument, false};
    return true;
}

bool fiber_resume(struct fiber *f) {
    if (!f || !f->sp || f->done || current) return false;
    current = f;
    fiber_switch(&scheduler, f->sp);
    current = NULL;
    return !f->done;
}
