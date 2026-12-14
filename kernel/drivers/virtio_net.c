/*
 * EchOS — VirtIO network driver, legacy PCI I/O interface.
 *
 * The legacy interface is used because it needs no PCI capability parsing:
 * BAR0 is an I/O window, the queue is handed to the device as a page frame
 * number, and the device computes the ring layout itself. That layout is
 * fixed by the legacy specification:
 *
 *   descriptor table   num * 16 bytes
 *   available ring     4 + 2 * num bytes, immediately after the descriptors
 *   padding            up to the next 4096-byte boundary
 *   used ring          4 + 8 * num bytes
 *
 * Two things matter for correctness and were wrong in the first draft:
 *
 *   - the ring memory must be *physically* contiguous, because the device
 *     receives a physical page frame number. Kernel .bss is part of the
 *     contiguous kernel image, so static ring buffers are used and translated
 *     with vmm_virt_to_phys(). Heap memory would not do: the heap maps
 *     arbitrary frames behind one virtual range.
 *   - buffers handed to the device must also be physical addresses, so the
 *     packet buffers are static as well.
 *
 * The driver keeps at most VIRTIO_NET_QUEUE_SIZE descriptors in flight and
 * refuses a transmit while all of them are still owned by the device, instead
 * of overwriting a buffer the device may still be reading.
 */

#include <echos/virtio_net.h>
#include <echos/net.h>
#include <echos/pci.h>
#include <echos/io.h>
#include <echos/types.h>
#include <echos/kprintf.h>
#include <echos/vmm.h>

#define RX_BUF_SIZE 2048
#define TX_BUF_SIZE 2048
#define ACTIVE_DESCRIPTORS VIRTIO_NET_QUEUE_SIZE

struct vring {
    uint8_t *memory;          /* ring memory (physical==virt_to_phys) */
    uint64_t memory_bytes;
    struct virtq_desc *desc;
    struct virtq_avail *avail;
    struct virtq_used *used;
    uint16_t num;             /* queue size reported by the device */
    uint16_t last_used;       /* used-ring index already consumed */
    uint16_t next_avail;      /* avail-ring index to write next */
};

static uint16_t io_base;
static bool ready;
static bool link_feature;
static uint8_t mac_address[ETH_ADDR_LEN];
static struct nic_stats stats;

/* Physically contiguous, page-aligned ring memory (kernel image is too). */
static uint8_t rx_ring_memory[VIRTIO_NET_RING_BYTES] __attribute__((aligned(4096)));
static uint8_t tx_ring_memory[VIRTIO_NET_RING_BYTES] __attribute__((aligned(4096)));

/* Packet buffers, also physical: they are DMA targets. */
static uint8_t rx_buffers[ACTIVE_DESCRIPTORS][RX_BUF_SIZE] __attribute__((aligned(64)));
static uint8_t tx_buffers[ACTIVE_DESCRIPTORS][TX_BUF_SIZE] __attribute__((aligned(64)));

static struct vring rx_vq;
static struct vring tx_vq;

static uint16_t tx_submitted;
static uint16_t tx_completed;
static uint16_t rx_count, tx_count;

/* ---- port I/O --------------------------------------------------------- */

static void vio_outb(uint16_t offset, uint8_t value) { outb((uint16_t)(io_base + offset), value); }
static void vio_outw(uint16_t offset, uint16_t value) { outw((uint16_t)(io_base + offset), value); }
static void vio_outl(uint16_t offset, uint32_t value) { outl((uint16_t)(io_base + offset), value); }
static uint8_t vio_inb(uint16_t offset) { return inb((uint16_t)(io_base + offset)); }
static uint16_t vio_inw(uint16_t offset) { return inw((uint16_t)(io_base + offset)); }
static uint32_t vio_inl(uint16_t offset) { return inl((uint16_t)(io_base + offset)); }

static uint64_t align_up(uint64_t value, uint64_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

/* Build the legacy ring layout inside `memory`. */
static bool ring_init(struct vring *vq, uint8_t *memory, uint16_t num) {
    uint64_t desc_bytes = (uint64_t)num * sizeof(struct virtq_desc);
    uint64_t avail_bytes = 4 + 2ull * num;
    uint64_t used_offset = align_up(desc_bytes + avail_bytes, 4096);
    uint64_t used_bytes = 4 + 8ull * num;
    uint64_t total = align_up(used_offset + used_bytes, 4096);

    if (total > VIRTIO_NET_RING_BYTES) {
        return false;
    }

    for (uint64_t i = 0; i < total; i++) {
        memory[i] = 0;
    }

    vq->memory = memory;
    vq->memory_bytes = total;
    vq->desc = (struct virtq_desc *)memory;
    vq->avail = (struct virtq_avail *)(memory + desc_bytes);
    vq->used = (struct virtq_used *)(memory + used_offset);
    vq->num = num;
    vq->last_used = 0;
    vq->next_avail = 0;
    return true;
}

static bool setup_queue(uint16_t queue_index, struct vring *vq, uint8_t *memory) {
    vio_outw(VIRTIO_PCI_QUEUE_SEL, queue_index);

    uint16_t num = vio_inw(VIRTIO_PCI_QUEUE_NUM);
    if (num == 0) {
        kprintf("VirtIO-net: queue %u not offered by the device\n",
                (unsigned)queue_index);
        return false;
    }
    /* Legacy queue size is read-only. The available and used ring offsets
     * must match the device even when we publish fewer buffers. */
    if (!ring_init(vq, memory, num)) {
        kprintf("VirtIO-net: queue %u needs more ring memory than reserved\n",
                (unsigned)queue_index);
        return false;
    }

    uint64_t physical = vmm_virt_to_phys((uint64_t)memory);
    if (physical == 0 || (physical & 0xFFF) != 0) {
        kprintf("VirtIO-net: queue %u memory is not page aligned\n",
                (unsigned)queue_index);
        return false;
    }

    vio_outl(VIRTIO_PCI_QUEUE_PFN, (uint32_t)(physical / 4096));
    return true;
}

/* ---- transmit completion --------------------------------------------- */

static void reclaim_tx(void) {
    while (tx_completed != tx_vq.used->idx) {
        tx_completed++;
        stats.tx_reclaimed++;
    }
}

static void publish_rx(uint16_t descriptor) {
    rx_vq.desc[descriptor].addr =
        vmm_virt_to_phys((uint64_t)rx_buffers[descriptor]);
    rx_vq.desc[descriptor].len = RX_BUF_SIZE;
    rx_vq.desc[descriptor].flags = VIRTQ_DESC_F_WRITE;
    rx_vq.desc[descriptor].next = 0;

    rx_vq.avail->ring[rx_vq.next_avail % rx_vq.num] = descriptor;
    __sync_synchronize();
    rx_vq.next_avail++;
    rx_vq.avail->idx = rx_vq.next_avail;
    __sync_synchronize();
    if (ready) vio_outw(VIRTIO_PCI_QUEUE_NOTIFY, 0);
}

/* ---- public interface ------------------------------------------------- */

bool virtio_net_init(void) {
    ready = false;
    link_feature = false;

    /* Only the legacy device is supported: the modern (0x1041) device exposes
     * its registers through PCI capabilities, not BAR0 I/O offsets. */
    const struct pci_device *dev = NULL;
    bool saw_modern = false;
    for (uint64_t i = 0; i < pci_device_count(); i++) {
        const struct pci_device *d = pci_device_at(i);
        if (d == NULL || d->vendor_id != VIRTIO_VENDOR_ID) continue;
        if (d->device_id == VIRTIO_NET_DEVICE_ID_LEGACY) {
            dev = d;
            break;
        }
        if (d->device_id == VIRTIO_NET_DEVICE_ID_MODERN) {
            saw_modern = true;
        }
    }

    if (dev == NULL) {
        if (saw_modern) {
            kprintf("VirtIO-net: only a modern (0x1041) device is present; "
                    "this driver implements the legacy interface\n");
        }
        return false;
    }

    if (dev->bar_count == 0 || dev->bars[0].base == 0 || !dev->bars[0].is_io ||
        dev->bars[0].size < 0x14) {
        kprintf("VirtIO-net: BAR0 is not a usable I/O window\n");
        return false;
    }
    /* Firmware may leave bus mastering disabled when booting from CD. */
    struct pci_address address = {dev->bus, dev->slot, dev->function};
    uint16_t command = pci_config_read16(address, 4);
    pci_config_write32(address, 4, command | 5u);
    io_base = (uint16_t)dev->bars[0].base;

    /* Reset, then bring the device up through the required status ladder. */
    vio_outb(VIRTIO_PCI_STATUS, 0);
    vio_outb(VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE);
    vio_outb(VIRTIO_PCI_STATUS,
             VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);

    uint32_t features = vio_inl(VIRTIO_PCI_HOST_FEATURES);
    uint32_t guest_features = 0;
    if (features & (1u << VIRTIO_NET_F_MAC)) {
        guest_features |= (1u << VIRTIO_NET_F_MAC);
    }
    if (features & (1u << VIRTIO_NET_F_STATUS)) {
        guest_features |= (1u << VIRTIO_NET_F_STATUS);
        link_feature = true;
    }
    /* Never negotiate MRG_RXBUF: this driver hands out one buffer per packet
     * and does not understand the multi-buffer format. */

    vio_outl(VIRTIO_PCI_GUEST_FEATURES, guest_features);
    vio_outb(VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                                    VIRTIO_STATUS_FEATURES_OK);

    uint8_t status = vio_inb(VIRTIO_PCI_STATUS);
    if ((status & VIRTIO_STATUS_FEATURES_OK) == 0) {
        kprintf("VirtIO-net: device rejected the negotiated features (status 0x%02x)\n",
                (unsigned)status);
        vio_outb(VIRTIO_PCI_STATUS, VIRTIO_STATUS_FAILED);
        return false;
    }

    if (guest_features & (1u << VIRTIO_NET_F_MAC)) {
        for (int i = 0; i < ETH_ADDR_LEN; i++) {
            mac_address[i] = vio_inb((uint16_t)(VIRTIO_PCI_CONFIG + i));
        }
    } else {
        uint8_t fallback[ETH_ADDR_LEN] = {0x02, 0x45, 0x43, 0x48, 0x4F, 0x53};
        for (int i = 0; i < ETH_ADDR_LEN; i++) mac_address[i] = fallback[i];
    }

    if (!setup_queue(0, &rx_vq, rx_ring_memory)) return false;
    if (!setup_queue(1, &tx_vq, tx_ring_memory)) return false;

    /* Offer receive buffers. */
    rx_count = rx_vq.num < ACTIVE_DESCRIPTORS ? rx_vq.num : ACTIVE_DESCRIPTORS;
    stats.rx_descriptors = rx_count;
    tx_count = tx_vq.num < ACTIVE_DESCRIPTORS ? tx_vq.num : ACTIVE_DESCRIPTORS;
    for (uint16_t i = 0; i < rx_count; i++) {
        publish_rx(i);
    }

    tx_submitted = 0;
    tx_completed = 0;

    vio_outb(VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                                    VIRTIO_STATUS_FEATURES_OK |
                                    VIRTIO_STATUS_DRIVER_OK);

    /* Acknowledge anything the device raised while we configured it. */
    (void)vio_inb(VIRTIO_PCI_ISR);

    ready = true;
    kprintf("VirtIO-net: legacy device at I/O 0x%04x, queues %u/%u, "
            "%u descriptors resident, MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
            (unsigned)io_base, (unsigned)rx_vq.num, (unsigned)tx_vq.num,
            (unsigned)rx_count, mac_address[0], mac_address[1],
            mac_address[2], mac_address[3], mac_address[4], mac_address[5]);
    return true;
}

bool virtio_net_ready(void) { return ready; }

bool virtio_net_link_up(void) {
    if (!ready) return false;
    if (!link_feature) return true; /* no status word: assume up */
    return (vio_inw((uint16_t)(VIRTIO_PCI_CONFIG + 6)) & VIRTIO_NET_S_LINK_UP) != 0;
}

uint64_t virtio_net_mac(uint8_t *mac) {
    if (!ready || mac == NULL) return 0;
    for (int i = 0; i < ETH_ADDR_LEN; i++) mac[i] = mac_address[i];
    return ETH_ADDR_LEN;
}

int virtio_net_send(const void *data, uint64_t length) {
    if (!ready || data == NULL || length == 0 ||
        length > TX_BUF_SIZE - VIRTIO_NET_HDR_SIZE) {
        return -1;
    }

    reclaim_tx();

    if ((uint16_t)(tx_submitted - tx_completed) >= tx_count) {
        stats.tx_busy++;
        return -1; /* every descriptor is still owned by the device */
    }

    uint16_t slot = (uint16_t)(tx_submitted % tx_count);
    uint8_t *buffer = tx_buffers[slot];

    struct virtio_net_hdr *hdr = (struct virtio_net_hdr *)buffer;
    hdr->flags = 0;
    hdr->gso_type = 0;
    hdr->hdr_len = 0;
    hdr->gso_size = 0;
    hdr->csum_start = 0;
    hdr->csum_offset = 0;

    const uint8_t *source = data;
    for (uint64_t i = 0; i < length; i++) {
        buffer[VIRTIO_NET_HDR_SIZE + i] = source[i];
    }

    uint64_t physical = vmm_virt_to_phys((uint64_t)buffer);
    if (physical == 0) {
        stats.tx_errors++;
        return -1;
    }

    tx_vq.desc[slot].addr = physical;
    tx_vq.desc[slot].len = (uint32_t)(VIRTIO_NET_HDR_SIZE + length);
    tx_vq.desc[slot].flags = 0;
    tx_vq.desc[slot].next = 0;

    tx_vq.avail->ring[tx_vq.next_avail % tx_vq.num] = slot;
    __sync_synchronize();
    tx_vq.next_avail++;
    tx_vq.avail->idx = tx_vq.next_avail;
    __sync_synchronize();

    vio_outw(VIRTIO_PCI_QUEUE_NOTIFY, 1);

    tx_submitted++;
    stats.tx_packets++;
    return (int)length;
}

int virtio_net_recv(void *buffer, uint64_t max_length) {
    if (!ready || buffer == NULL || max_length == 0) {
        return -1;
    }

    if (rx_vq.last_used == rx_vq.used->idx) {
        return 0;
    }

    const struct virtq_used_elem *element =
        &rx_vq.used->ring[rx_vq.last_used % rx_vq.num];
    uint16_t descriptor = (uint16_t)element->id;
    uint32_t written = element->len;
    rx_vq.last_used++;

    if (descriptor >= rx_count) {
        stats.rx_dropped++;
        return -1;
    }
    uint64_t available = written;
    if (available > RX_BUF_SIZE) available = RX_BUF_SIZE;
    if (available < VIRTIO_NET_HDR_SIZE) {
        stats.rx_dropped++;
        publish_rx(descriptor); /* hand the buffer back regardless */
        return -1;
    }

    uint64_t data_length = available - VIRTIO_NET_HDR_SIZE;
    if (data_length > max_length) {
        stats.rx_truncated++;
        data_length = max_length;
    }

    const uint8_t *source = rx_buffers[descriptor] + VIRTIO_NET_HDR_SIZE;
    uint8_t *destination = buffer;
    for (uint64_t i = 0; i < data_length; i++) {
        destination[i] = source[i];
    }

    publish_rx(descriptor);
    stats.rx_packets++;
    return (int)data_length;
}

const struct nic_stats *virtio_net_get_stats(void) { return &stats; }

void virtio_net_poll(void) {
    if (!ready) return;
    /* Reading the ISR acknowledges the interrupt the device raised. */
    (void)vio_inb(VIRTIO_PCI_ISR);
    reclaim_tx();
}

const struct nic_driver virtio_nic = {
    .kind = ECHOS_NIC_VIRTIO, .init = virtio_net_init,
    .link_up = virtio_net_link_up, .mac = virtio_net_mac,
    .send = virtio_net_send, .recv = virtio_net_recv, .stats = &stats,
};
