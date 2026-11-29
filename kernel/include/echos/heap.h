/* EchOS — kernel heap (boundary-tagged, page-backed) */
#ifndef ECHOS_HEAP_H
#define ECHOS_HEAP_H

#include <echos/types.h>
#include <echos/vmm.h>

/*
 * The heap is a virtual range of its own, above the kernel image and below
 * the device MMIO window. It grows upwards in 64 KiB chunks: each chunk is
 * backed by freshly allocated physical frames and mapped writable and
 * non-executable, so heap data can never be executed and no physical memory
 * is spent until it is needed.
 */
#define HEAP_BASE 0xffffffffa0000000ULL
#define HEAP_SIZE (512ULL * 1024 * 1024)
#define HEAP_LIMIT (HEAP_BASE + HEAP_SIZE) /* == VMM_MMIO_BASE */

#define HEAP_CHUNK (64ULL * 1024)
#define HEAP_ALIGNMENT 16ULL

/* Map the first chunk. Returns false when no physical frame is available. */
bool heap_init(void);

/* Allocate zeroed memory, or NULL when the request cannot be satisfied. */
void *kmalloc(size_t size);
void *kcalloc(size_t count, size_t size);
void *krealloc(void *pointer, size_t size);
void kfree(void *pointer);

/* Statistics, computed by walking the block list. */
uint64_t heap_mapped_bytes(void);
uint64_t heap_free_bytes(void);
uint64_t heap_used_bytes(void);
uint64_t heap_alloc_count(void);
uint64_t heap_chunk_count(void);

#endif /* ECHOS_HEAP_H */
