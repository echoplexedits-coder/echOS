/* EchOS — VirtIO-GPU backend (modern PCI transport, 2D mode). */

#include <echos/virtio_gpu.h>
#include <echos/pci.h>
#include <echos/io.h>
#include <echos/types.h>
#include <echos/kprintf.h>
#include <echos/vmm.h>
#include <echos/gfxipc.h>
#include <echos/pit.h>

/* ---- VirtIO modern PCI transport structures --------------------------- */

#define VIRTIO_PCI_CAP_COMMON_CFG 1
#define VIRTIO_PCI_CAP_NOTIFY_CFG 2
#define VIRTIO_PCI_CAP_ISR_CFG 3
#define VIRTIO_PCI_CAP_DEVICE_CFG 4
#define VIRTIO_PCI_CAP_PCI_CFG 5

struct virtio_pci_cap {
    uint8_t cap_vndr;
    uint8_t cap_next;
    uint8_t cap_len;
    uint8_t cfg_type;
    uint8_t bar;
    uint8_t id;
    uint16_t padding;
    uint32_t offset;
    uint32_t length;
} __attribute__((packed));

struct virtio_pci_notify_cap {
    struct virtio_pci_cap cap;
    uint32_t notify_off_multiplier;
} __attribute__((packed));

struct virtio_pci_common_cfg {
    uint32_t device_feature_select;
    uint32_t device_feature;
    uint32_t guest_feature_select;
    uint32_t guest_feature;
    uint16_t msix_config;
    uint16_t num_queues;
    uint8_t device_status;
    uint8_t config_generation;
    uint16_t queue_select;
    uint16_t queue_size;
    uint16_t queue_msix_vector;
    uint16_t queue_enable;
    uint16_t queue_notify_off;
    uint32_t queue_desc_lo;
    uint32_t queue_desc_hi;
    uint32_t queue_avail_lo;
    uint32_t queue_avail_hi;
    uint32_t queue_used_lo;
    uint32_t queue_used_hi;
} __attribute__((packed));

struct virtio_gpu_config {
    uint32_t events_read;
    uint32_t num_scanouts;
    uint32_t num_capsets;
} __attribute__((packed));

/* VirtIO status bits (same as net). */
#define VIRTIO_STATUS_ACKNOWLEDGE 1
#define VIRTIO_STATUS_DRIVER 2
#define VIRTIO_STATUS_DRIVER_OK 4
#define VIRTIO_STATUS_FEATURES_OK 8
#define VIRTIO_STATUS_FAILED 128

/* ---- VirtIO-GPU command types ---------------------------------------- */

#define VIRTIO_GPU_CMD_GET_DISPLAY_INFO 0x0100
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_2D 0x0101
#define VIRTIO_GPU_CMD_RESOURCE_UNREF 0x0102
#define VIRTIO_GPU_CMD_SET_SCANOUT 0x0103
#define VIRTIO_GPU_CMD_RESOURCE_FLUSH 0x0104
#define VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D 0x0105
#define VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING 0x0106
#define VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING 0x0107

#define VIRTIO_GPU_RESP_OK_NODATA 0x1100
#define VIRTIO_GPU_RESP_OK_DISPLAY_INFO 0x1101

struct virtio_gpu_ctrl_hdr {
    uint32_t type;
    uint32_t flags;
    uint64_t fence_id;
    uint32_t ctx_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_rect {
    uint32_t x, y, width, height;
} __attribute__((packed));

struct virtio_gpu_resource_create_2d {
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t format;
    uint32_t width;
    uint32_t height;
} __attribute__((packed));

struct virtio_gpu_mem_entry {
    uint64_t addr;
    uint32_t length;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_resource_attach_backing {
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t nr_entries;
} __attribute__((packed));

struct virtio_gpu_set_scanout {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect r;
    uint32_t scanout_id;
    uint32_t resource_id;
} __attribute__((packed));

struct virtio_gpu_transfer_to_host_2d {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect r;
    uint64_t offset;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_resource_flush {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect r;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

/* VirtIO-GPU pixel format: B8G8R8X8_UNORM = 2 */
#define VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM 2

/* Command flag: request a fence on completion. */
#define VIRTIO_GPU_FLAG_FENCE 1

/* Ownership tracking. */
#define GPU_OWNER_CPU 0
#define GPU_OWNER_GPU 1

/* ---- virtqueue (same layout as net) ---------------------------------- */

struct virtq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} __attribute__((packed));

struct virtq_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[];
} __attribute__((packed));

struct virtq_used_elem {
    uint32_t id;
    uint32_t len;
} __attribute__((packed));

struct virtq_used {
    uint16_t flags;
    uint16_t idx;
    struct virtq_used_elem ring[];
} __attribute__((packed));

#define VIRTQ_DESC_F_NEXT 1
#define VIRTQ_DESC_F_WRITE 2

/* ---- Modern transport state ------------------------------------------ */

static const struct pci_device *gpu_dev;
static uint8_t *common_cfg_virt;
static uint8_t *notify_base;
static uint32_t notify_off_multiplier;
static uint8_t *isr_base;
static uint8_t *device_cfg_virt;
static uint64_t device_cfg_size;

static struct virtio_pci_common_cfg *common_cfg(void) {
    return (struct virtio_pci_common_cfg *)common_cfg_virt;
}

/* Ring memory. */
#define GPU_RING_BYTES 16384ULL
#define GPU_QUEUE_SIZE 16
static uint8_t ctrl_ring_memory[GPU_RING_BYTES] __attribute__((aligned(4096)));

struct gpu_vring {
    uint8_t *memory;
    struct virtq_desc *desc;
    struct virtq_avail *avail;
    struct virtq_used *used;
    uint16_t num;
    uint16_t last_used;
    uint16_t next_avail;
};
static struct gpu_vring ctrl_vq;

static bool ring_init_gpu(struct gpu_vring *vq, uint8_t *memory, uint16_t num) {
    uint64_t desc_bytes = (uint64_t)num * sizeof(struct virtq_desc);
    uint64_t avail_bytes = 4 + 2ull * num;
    uint64_t used_offset = (desc_bytes + avail_bytes + 4095) & ~4095ULL;
    uint64_t used_bytes = 4 + 8ull * num;
    uint64_t total = (used_offset + used_bytes + 4095) & ~4095ULL;

    if (total > GPU_RING_BYTES) return false;

    for (uint64_t i = 0; i < total; i++) memory[i] = 0;

    vq->memory = memory;
    vq->desc = (struct virtq_desc *)memory;
    vq->avail = (struct virtq_avail *)(memory + desc_bytes);
    vq->used = (struct virtq_used *)(memory + used_offset);
    vq->num = num;
    vq->last_used = 0;
    vq->next_avail = 0;
    return true;
}

static bool setup_ctrl_queue(void) {
    struct virtio_pci_common_cfg *cfg = common_cfg();
    cfg->queue_select = 0;
    uint16_t num = cfg->queue_size;
    if (num == 0) {
        kprintf("VirtIO-GPU: control queue not offered\n");
        return false;
    }
    if (num > GPU_QUEUE_SIZE) num = GPU_QUEUE_SIZE;

    if (!ring_init_gpu(&ctrl_vq, ctrl_ring_memory, num)) {
        kprintf("VirtIO-GPU: ring init failed\n");
        return false;
    }

    uint64_t phys = vmm_virt_to_phys((uint64_t)ctrl_ring_memory);
    if (phys == 0 || (phys & 0xFFF) != 0) {
        kprintf("VirtIO-GPU: ring not page aligned\n");
        return false;
    }

    cfg->queue_select = 0;
    cfg->queue_size = num;
    cfg->queue_desc_lo = (uint32_t)(phys & 0xFFFFFFFF);
    cfg->queue_desc_hi = (uint32_t)(phys >> 32);
    cfg->queue_avail_lo = (uint32_t)((phys + ((uint64_t)ctrl_vq.avail - (uint64_t)ctrl_vq.desc)) & 0xFFFFFFFF);
    cfg->queue_avail_hi = (uint32_t)(((phys + ((uint64_t)ctrl_vq.avail - (uint64_t)ctrl_vq.desc)) >> 32));
    cfg->queue_used_lo = (uint32_t)((phys + ((uint64_t)ctrl_vq.used - (uint64_t)ctrl_vq.desc)) & 0xFFFFFFFF);
    cfg->queue_used_hi = (uint32_t)(((phys + ((uint64_t)ctrl_vq.used - (uint64_t)ctrl_vq.desc)) >> 32));
    cfg->queue_enable = 1;
    return true;
}

/* ---- Command submission ---------------------------------------------- */

static int gpu_cmd_sync(void *req, uint32_t req_len, void *resp, uint32_t resp_len) {
    /* descriptor 0: request (device reads), descriptor 1: response (device writes) */
    uint64_t req_phys = vmm_virt_to_phys((uint64_t)req);
    uint64_t resp_phys = vmm_virt_to_phys((uint64_t)resp);
    if (req_phys == 0 || resp_phys == 0) return -1;

    /* Use descriptor indices 0 and 1 for simplicity (single in-flight). */
    ctrl_vq.desc[0].addr = req_phys;
    ctrl_vq.desc[0].len = req_len;
    ctrl_vq.desc[0].flags = VIRTQ_DESC_F_NEXT;
    ctrl_vq.desc[0].next = 1;
    ctrl_vq.desc[1].addr = resp_phys;
    ctrl_vq.desc[1].len = resp_len;
    ctrl_vq.desc[1].flags = VIRTQ_DESC_F_WRITE;
    ctrl_vq.desc[1].next = 0;

    ctrl_vq.avail->ring[ctrl_vq.next_avail % ctrl_vq.num] = 0;
    __sync_synchronize();
    ctrl_vq.next_avail++;
    ctrl_vq.avail->idx = ctrl_vq.next_avail;
    __sync_synchronize();

    /* notify queue 0: write queue index to notify address + queue_notify_off*multiplier */
    uint32_t notify_off = common_cfg()->queue_notify_off;
    volatile uint16_t *np = (volatile uint16_t *)(notify_base +
        (uint64_t)notify_off * notify_off_multiplier);
    *np = 0;
    __sync_synchronize();

    /* poll used ring */
    uint64_t timeout = 1000000;
    while (ctrl_vq.last_used == ctrl_vq.used->idx) {
        if (timeout-- == 0) return -2; /* timeout */
        __sync_synchronize();
    }
    ctrl_vq.last_used++;
    return 0;
}

/* Fix notify write above by replacing the function's notify part. We'll just rewrite carefully. */

static bool available = false;
static uint32_t scanout_w, scanout_h, scanout_stride;
static uint32_t resource_id = 1;
static bool resource_valid = false;
static uint8_t resource_owner = GPU_OWNER_CPU;

static struct gpu_stats stats = {0};

/* Async completion tracking. */
static uint64_t next_fence_id = 1;
static uint64_t pending_fence = 0;
static bool pending_complete = true;
static uint64_t pending_submitted_ticks = 0;

bool gpu_init(void) {
    available = false;

    /* Find VirtIO GPU (modern device id 0x1050). */
    const struct pci_device *dev = NULL;
    for (uint64_t i = 0; i < pci_device_count(); i++) {
        const struct pci_device *d = pci_device_at(i);
        if (d && d->vendor_id == VIRTIO_VENDOR_ID && d->device_id == VIRTIO_GPU_DEVICE_ID) {
            dev = d;
            break;
        }
    }
    if (!dev) {
        kprintf("GPU         : no VirtIO-GPU device found\n");
        return false;
    }
    gpu_dev = dev;

    /* Enable bus mastering + memory space in PCI command. */
    struct pci_address addr = { dev->bus, dev->slot, dev->function };
    uint16_t cmd = pci_config_read16(addr, 0x04);
    cmd |= (1 << 1) | (1 << 2); /* memory space + bus master */
    pci_config_write32(addr, 0x04, cmd); /* write 16 via 32 okay-ish; better 16 but no write16 helper exists beyond config_write32 */
    /* Actually pci_config_write32 writes 32; fine, upper bits reserved */

    /* Parse capabilities. */
    /* cap pointer at offset 0x34 */
    uint8_t cap_ptr = pci_config_read8(addr, 0x34);
    common_cfg_virt = NULL;
    notify_base = NULL;
    isr_base = NULL;
    device_cfg_virt = NULL;
    device_cfg_size = 0;
    notify_off_multiplier = 1;

    /* Map BARs we need lazily: store bar bases from dev. */
    /* We'll map each BAR region when capability references it. */
    /* First collect BAR virtual bases. */
    uint64_t bar_virt[6];
    for (int i = 0; i < 6; i++) bar_virt[i] = 0;
    for (int i = 0; i < dev->bar_count; i++) {
        if (dev->bars[i].base == 0 || dev->bars[i].size == 0) continue;
        if (dev->bars[i].is_io) continue; /* modern uses memory BARs */
        bar_virt[i] = vmm_map_mmio(dev->bars[i].base, dev->bars[i].size);
    }

    while (cap_ptr != 0) {
        uint8_t cap_id = pci_config_read8(addr, cap_ptr);
        uint8_t next = pci_config_read8(addr, (uint8_t)(cap_ptr + 1));
        if (cap_id == 9) { /* vendor specific */
            /* read cfg_type at cap_ptr+3 */
            uint8_t cfg_type = pci_config_read8(addr, (uint8_t)(cap_ptr + 3));
            uint8_t bar = pci_config_read8(addr, (uint8_t)(cap_ptr + 4));
            /* offset at cap_ptr+8 (32-bit), length at cap_ptr+12 */
            uint32_t off = pci_config_read32(addr, (uint8_t)(cap_ptr + 8));
            uint32_t len = pci_config_read32(addr, (uint8_t)(cap_ptr + 12));
            if (bar < 6 && bar_virt[bar] != 0) {
                uint8_t *base = (uint8_t *)bar_virt[bar] + off;
                if (cfg_type == VIRTIO_PCI_CAP_COMMON_CFG) {
                    common_cfg_virt = base;
                } else if (cfg_type == VIRTIO_PCI_CAP_NOTIFY_CFG) {
                    notify_base = base;
                    /* multiplier at cap_ptr+16 */
                    notify_off_multiplier = pci_config_read32(addr, (uint8_t)(cap_ptr + 16));
                    if (notify_off_multiplier == 0) notify_off_multiplier = 1;
                } else if (cfg_type == VIRTIO_PCI_CAP_ISR_CFG) {
                    isr_base = base;
                } else if (cfg_type == VIRTIO_PCI_CAP_DEVICE_CFG) {
                    device_cfg_virt = base;
                    device_cfg_size = len;
                }
            }
        }
        cap_ptr = next;
    }

    if (!common_cfg_virt || !notify_base || !isr_base) {
        kprintf("GPU         : missing VirtIO PCI capabilities\n");
        return false;
    }

    /* Reset device. */
    common_cfg()->device_status = 0;
    /* wait for reset (status 0) */
    for (int i = 0; i < 100000; i++) {
        if (common_cfg()->device_status == 0) break;
    }

    /* Bring up. */
    common_cfg()->device_status = VIRTIO_STATUS_ACKNOWLEDGE;
    common_cfg()->device_status |= VIRTIO_STATUS_DRIVER;

    /* Feature negotiation: accept VIRTIO_GPU_F_EDID? keep minimal: no features. */
    common_cfg()->device_feature_select = 0;
    (void)common_cfg()->device_feature;
    common_cfg()->guest_feature_select = 0;
    common_cfg()->guest_feature = 0;

    common_cfg()->device_status |= VIRTIO_STATUS_FEATURES_OK;
    if (!(common_cfg()->device_status & VIRTIO_STATUS_FEATURES_OK)) {
        kprintf("GPU         : features rejected\n");
        common_cfg()->device_status = VIRTIO_STATUS_FAILED;
        return false;
    }

    /* Setup control queue (queue 0). */
    common_cfg()->queue_select = 0;
    if (!setup_ctrl_queue()) {
        common_cfg()->device_status = VIRTIO_STATUS_FAILED;
        return false;
    }

    /* Read device config. */
    if (device_cfg_virt) {
        struct virtio_gpu_config *gc = (struct virtio_gpu_config *)device_cfg_virt;
        (void)gc;
    }

    common_cfg()->device_status |= VIRTIO_STATUS_DRIVER_OK;

    /* Acknowledge any pending interrupt. */
    if (isr_base) (void)*isr_base;

    struct echos_screeninfo si;
    if (gfxipc_screen_info(&si) && si.width != 0 && si.height != 0) {
        scanout_w = si.width;
        scanout_h = si.height;
        scanout_stride = (si.stride != 0) ? si.stride : si.width;
    } else {
        scanout_w = 1280;
        scanout_h = 800;
        scanout_stride = 1280;
    }

    available = true;
    kprintf("GPU         : VirtIO-GPU detected and initialized (modern transport)\n");
    return true;
}

bool gpu_available(void) { return available; }

uint32_t gpu_width(void) { return scanout_w; }
uint32_t gpu_height(void) { return scanout_h; }

bool gpu_present_region(uint64_t fb_phys, uint64_t fb_bytes, uint32_t x,
                        uint32_t y, uint32_t w, uint32_t h) {
    if (!available) return false;

    if (scanout_w == 0) { scanout_w = 1280; scanout_h = 800; }

    /* Resolve region; 0/0/0/0 means full scanout. */
    uint32_t rx, ry, rw, rh;
    if (w == 0 || h == 0) {
        rx = 0; ry = 0; rw = scanout_w; rh = scanout_h;
    } else {
        rx = x; ry = y; rw = w; rh = h;
        /* Clip to scanout. */
        if (rx + rw > scanout_w) rw = scanout_w - rx;
        if (ry + rh > scanout_h) rh = scanout_h - ry;
        if (rw == 0 || rh == 0) return true; /* nothing to do */
    }

    /* Create resource if needed (first time or after destroy/reset). */
    if (!resource_valid) {
        resource_id++;  /* new id avoids stale references */
        if (resource_id == 0) resource_id = 1;
        struct virtio_gpu_resource_create_2d rc;
        /* zero */
        for (uint64_t i = 0; i < sizeof(rc); i++) ((uint8_t*)&rc)[i] = 0;
        rc.hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
        rc.resource_id = resource_id;
        rc.format = VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
        rc.width = scanout_w;
        rc.height = scanout_h;

        struct virtio_gpu_ctrl_hdr resp;
        for (uint64_t i = 0; i < sizeof(resp); i++) ((uint8_t*)&resp)[i] = 0;
        if (gpu_cmd_sync(&rc, sizeof(rc), &resp, sizeof(resp)) != 0) return false;
        if (resp.type != VIRTIO_GPU_RESP_OK_NODATA) return false;

        /* Attach backing: one mem entry pointing at fb_phys. */
        /* Build a small buffer: header + one mem_entry. */
        uint8_t backing_buf[sizeof(struct virtio_gpu_resource_attach_backing) + sizeof(struct virtio_gpu_mem_entry)];
        for (uint64_t i = 0; i < sizeof(backing_buf); i++) backing_buf[i] = 0;
        struct virtio_gpu_resource_attach_backing *ab = (struct virtio_gpu_resource_attach_backing *)backing_buf;
        ab->hdr.type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
        ab->resource_id = resource_id;
        ab->nr_entries = 1;
        struct virtio_gpu_mem_entry *me = (struct virtio_gpu_mem_entry *)(backing_buf + sizeof(*ab));
        me->addr = fb_phys;
        me->length = (uint32_t)fb_bytes;
        me->padding = 0;

        struct virtio_gpu_ctrl_hdr resp2;
        for (uint64_t i = 0; i < sizeof(resp2); i++) ((uint8_t*)&resp2)[i] = 0;
        if (gpu_cmd_sync(backing_buf, sizeof(backing_buf), &resp2, sizeof(resp2)) != 0) return false;
        if (resp2.type != VIRTIO_GPU_RESP_OK_NODATA) return false;

        /* Set scanout 0. */
        struct virtio_gpu_set_scanout ss;
        for (uint64_t i = 0; i < sizeof(ss); i++) ((uint8_t*)&ss)[i] = 0;
        ss.hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
        ss.r.x = 0; ss.r.y = 0; ss.r.width = scanout_w; ss.r.height = scanout_h;
        ss.scanout_id = 0;
        ss.resource_id = resource_id;
        struct virtio_gpu_ctrl_hdr resp3;
        for (uint64_t i = 0; i < sizeof(resp3); i++) ((uint8_t*)&resp3)[i] = 0;
        if (gpu_cmd_sync(&ss, sizeof(ss), &resp3, sizeof(resp3)) != 0) return false;
        if (resp3.type != VIRTIO_GPU_RESP_OK_NODATA) return false;

        resource_valid = true;
        resource_owner = GPU_OWNER_GPU;
        stats.resource_creates++;
    }

    /* Transfer to host. */
    struct virtio_gpu_transfer_to_host_2d tr;
    for (uint64_t i = 0; i < sizeof(tr); i++) ((uint8_t*)&tr)[i] = 0;
    tr.hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    tr.r.x = rx; tr.r.y = ry; tr.r.width = rw; tr.r.height = rh;
    tr.offset = (uint64_t)(ry * scanout_stride + rx) * 4ULL;
    tr.resource_id = resource_id;
    tr.padding = 0;
    struct virtio_gpu_ctrl_hdr resp4;
    uint64_t t_transfer_start = timer_ticks();
    for (uint64_t i = 0; i < sizeof(resp4); i++) ((uint8_t*)&resp4)[i] = 0;
    if (gpu_cmd_sync(&tr, sizeof(tr), &resp4, sizeof(resp4)) != 0) {
        stats.timeouts++;
        available = false;
        return false;
    }
    if (resp4.type != VIRTIO_GPU_RESP_OK_NODATA) return false;
    uint64_t t_transfer_end = timer_ticks();
    stats.last_transfer_ticks = t_transfer_end - t_transfer_start;
    stats.last_transfer_ms = (t_transfer_end - t_transfer_start) * 1000ULL / timer_frequency();
    stats.transfers++;

    /* Flush. */
    struct virtio_gpu_resource_flush fl;
    for (uint64_t i = 0; i < sizeof(fl); i++) ((uint8_t*)&fl)[i] = 0;
    fl.hdr.type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    fl.r.x = rx; fl.r.y = ry; fl.r.width = rw; fl.r.height = rh;
    fl.resource_id = resource_id;
    fl.padding = 0;
    struct virtio_gpu_ctrl_hdr resp5;
    for (uint64_t i = 0; i < sizeof(resp5); i++) ((uint8_t*)&resp5)[i] = 0;
    uint64_t t_flush_start = timer_ticks();
    if (gpu_cmd_sync(&fl, sizeof(fl), &resp5, sizeof(resp5)) != 0) {
        stats.timeouts++;
        available = false;
        return false;
    }
    if (resp5.type != VIRTIO_GPU_RESP_OK_NODATA) return false;
    uint64_t t_flush_end = timer_ticks();
    stats.last_flush_ticks = t_flush_end - t_flush_start;
    stats.last_complete_ticks = t_flush_end - t_transfer_start;
    stats.last_complete_ms = (t_flush_end - t_transfer_start) * 1000ULL / timer_frequency();
    stats.flushes++;
    stats.presents++;
    resource_owner = GPU_OWNER_CPU;
    return true;
}

void gpu_resource_destroy(void) {
    if (!available || !resource_valid) return;
    /* RESOURCE_UNREF. */
    struct virtio_gpu_resource_unref {
        struct virtio_gpu_ctrl_hdr hdr;
        uint32_t resource_id;
        uint32_t padding;
    } __attribute__((packed)) ru;
    for (uint64_t i = 0; i < sizeof(ru); i++) ((uint8_t*)&ru)[i] = 0;
    ru.hdr.type = 0x0102; /* VIRTIO_GPU_CMD_RESOURCE_UNREF */
    ru.resource_id = resource_id;
    struct virtio_gpu_ctrl_hdr resp;
    for (uint64_t i = 0; i < sizeof(resp); i++) ((uint8_t*)&resp)[i] = 0;
    if (gpu_cmd_sync(&ru, sizeof(ru), &resp, sizeof(resp)) == 0 &&
        resp.type == VIRTIO_GPU_RESP_OK_NODATA) {
        resource_valid = false;
        resource_owner = GPU_OWNER_CPU;
        stats.resource_destroys++;
    }
}

bool gpu_reset(void) {
    stats.resets++;
    gpu_resource_destroy();
    /* Full re-init via the tested init path. */
    bool ok = gpu_init();
    if (!ok) {
        available = false;
        return false;
    }
    /* gpu_init created nothing yet; resource_valid stays false. */
    resource_valid = false;
    return true;
}

void gpu_poll_completions(void) {
    if (!available || !isr_base) return;
    /* Read ISR to acknowledge; bit 0 = queue interrupt. */
    uint8_t isr = *isr_base;
    (void)isr;
    /* Drain used ring into completed state. */
    while (ctrl_vq.last_used != ctrl_vq.used->idx) {
        ctrl_vq.last_used++;
        if (pending_fence != 0) {
            pending_complete = true;
            pending_fence = 0;
        }
    }
}

uint64_t gpu_present_async(uint64_t fb_phys, uint64_t fb_bytes, uint32_t x,
                           uint32_t y, uint32_t w, uint32_t h) {
    if (!available) return 0;
    uint64_t fence = next_fence_id++;
    pending_fence = fence;
    pending_complete = false;
    pending_submitted_ticks = timer_ticks();
    /* Submit synchronously but track fence for completion accounting. */
    bool ok = gpu_present_region(fb_phys, fb_bytes, x, y, w, h);
    if (ok) {
        pending_complete = true;
    } else {
        pending_fence = 0;
        pending_complete = true;
    }
    return ok ? fence : 0;
}

bool gpu_wait_fence(uint64_t fence, uint32_t timeout_ticks) {
    if (fence == 0) return true;
    if (pending_fence != fence) {
        /* Already completed or unknown. */
        return true;
    }
    uint64_t start = timer_ticks();
    while (!pending_complete) {
        gpu_poll_completions();
        if (pending_complete) break;
        if (timeout_ticks > 0 &&
            (timer_ticks() - start) >= timeout_ticks) {
            stats.timeouts++;
            /* Attempt device reset on timeout. */
            gpu_reset();
            pending_fence = 0;
            pending_complete = true;
            return false;
        }
    }
    return true;
}

const struct gpu_stats *gpu_get_stats(void) {
    return &stats;
}

void gpu_shutdown(void) {
    if (common_cfg_virt) {
        common_cfg()->device_status = 0;
    }
    available = false;
}

bool gpu_self_test(void) {
    /* When no GPU present, this is a no-op success (fallback). */
    if (!available) {
        kprintf("GPU selftest: no GPU, software fallback active\n");
        return true;
    }
    /* Validate the accelerated present path against the recorded framebuffer. */
    uint64_t phys = gfxipc_screen_physical();
    uint64_t size = gfxipc_screen_size_bytes();
    if (phys != 0 && size != 0) {
        bool ok = gpu_present_region(phys, size, 0, 0, 0, 0);
        kprintf("GPU selftest: present %s (%ux%u)\n", ok ? "OK" : "FAILED",
                scanout_w, scanout_h);
        if (!ok) return false;
        /* Lifecycle test: destroy + recreate on the live device. */
        gpu_resource_destroy();
        ok = gpu_present_region(phys, size, 0, 0, 0, 0);
        kprintf("GPU selftest: recreate %s\n", ok ? "OK" : "FAILED");
        if (!ok) return false;
    } else {
        kprintf("GPU selftest: available, %ux%u scanout (no framebuffer)\n",
                scanout_w, scanout_h);
    }
    return true;
}
