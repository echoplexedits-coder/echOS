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

/* Present the current contents of the framebuffer (guest physical `fb_phys`,
 * size `fb_bytes`) to the scanout. Returns true on success. */
bool gpu_present(uint64_t fb_phys, uint64_t fb_bytes);

/* Tear down the GPU backend (best effort). */
void gpu_shutdown(void);

/* Self-test for the boot sequence. */
bool gpu_self_test(void);

#endif /* ECHOS_VIRTIO_GPU_H */
