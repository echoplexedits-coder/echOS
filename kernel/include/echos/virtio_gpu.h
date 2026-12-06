/* EchOS — GPU backend: detection and VirtIO-GPU (modern PCI transport). */

#ifndef ECHOS_VIRTIO_GPU_H
#define ECHOS_VIRTIO_GPU_H

#include <echos/types.h>
#include <echos/pci.h>

/* PCI class for a display controller. */
#define PCI_CLASS_DISPLAY 0x03

/* VirtIO PCI vendor (shared with all VirtIO devices). */
#define VIRTIO_VENDOR_ID 0x1AF4

/* VirtIO GPU PCI device id (modern, the only form GPUs come in). */
#define VIRTIO_GPU_DEVICE_ID 0x1050

/* GPU backend state. */
bool gpu_init(void);
bool gpu_available(void);

/* Dimensions of the scanout the GPU was configured for. */
uint32_t gpu_width(void);
uint32_t gpu_height(void);

/* Present a region of the framebuffer (guest physical `fb_phys`, size
 * `fb_bytes`) to the scanout. x/y/w/h are in pixels; 0/0/0/0 means the whole
 * framebuffer. Returns true on success. */
bool gpu_present_region(uint64_t fb_phys, uint64_t fb_bytes, uint32_t x,
                        uint32_t y, uint32_t w, uint32_t h);

/* Resource lifecycle. */
void gpu_resource_destroy(void);
bool gpu_reset(void);

/* Async completion. */
uint64_t gpu_present_async(uint64_t fb_phys, uint64_t fb_bytes, uint32_t x,
                           uint32_t y, uint32_t w, uint32_t h);
bool gpu_wait_fence(uint64_t fence, uint32_t timeout_ticks);
void gpu_poll_completions(void);

/* Stats. */
struct gpu_stats {
    uint64_t presents;
    uint64_t transfers;
    uint64_t flushes;
    uint64_t resets;
    uint64_t timeouts;
    uint64_t resource_creates;
    uint64_t resource_destroys;
    uint64_t last_transfer_ticks;
    uint64_t last_flush_ticks;
    uint64_t last_complete_ticks;
    uint64_t last_transfer_ms;
    uint64_t last_complete_ms;
};
const struct gpu_stats *gpu_get_stats(void);

/* Tear down the GPU backend (best effort). */
void gpu_shutdown(void);

/* Self-test for the boot sequence. */
bool gpu_self_test(void);

#endif /* ECHOS_VIRTIO_GPU_H */
