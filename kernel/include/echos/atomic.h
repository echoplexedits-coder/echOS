/* EchOS — atomic operations (Milestone 11) */
#ifndef ECHOS_ATOMIC_H
#define ECHOS_ATOMIC_H

#include <echos/types.h>

/*
 * Single-CPU atomics. These compile to `lock`-prefixed instructions on x86_64,
 * so they are also correct if this kernel ever runs on more than one CPU --
 * unlike a plain read-modify-write, which would lose updates. They are safe
 * from interrupt context and from any nesting depth: they never sleep, take no
 * lock the caller must know about, and never disable interrupts.
 *
 * They are *not* a substitute for a critical section around a multi-step
 * invariant: two atomics are not one atomic step. Use a spinlock for that.
 */

static inline uint64_t atomic_load(const volatile uint64_t *address) {
    return __atomic_load_n(address, __ATOMIC_SEQ_CST);
}

static inline void atomic_store(volatile uint64_t *address, uint64_t value) {
    __atomic_store_n(address, value, __ATOMIC_SEQ_CST);
}

/* Add and return the value the word held before the addition. */
static inline uint64_t atomic_fetch_add(volatile uint64_t *address,
                                        uint64_t value) {
    return __atomic_fetch_add(address, value, __ATOMIC_SEQ_CST);
}

static inline uint64_t atomic_fetch_sub(volatile uint64_t *address,
                                        uint64_t value) {
    return __atomic_fetch_sub(address, value, __ATOMIC_SEQ_CST);
}

static inline uint64_t atomic_add(volatile uint64_t *address, uint64_t value) {
    return __atomic_add_fetch(address, value, __ATOMIC_SEQ_CST);
}

static inline uint64_t atomic_sub(volatile uint64_t *address, uint64_t value) {
    return __atomic_sub_fetch(address, value, __ATOMIC_SEQ_CST);
}

/* Compare-and-swap: store `desired` when the word equals `expected`. */
static inline bool atomic_cas(volatile uint64_t *address, uint64_t expected,
                              uint64_t desired) {
    return __atomic_compare_exchange_n(address, &expected, desired, false,
                                       __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

static inline uint64_t atomic_exchange(volatile uint64_t *address,
                                       uint64_t value) {
    return __atomic_exchange_n(address, value, __ATOMIC_SEQ_CST);
}

#endif /* ECHOS_ATOMIC_H */
