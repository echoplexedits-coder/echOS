/* EchOS — VirtIO network device driver (legacy I/O mode). */

#include <echos/virtio_net.h>
#include <echos/pci.h>
#include <echos/io.h>
#include <echos/types.h>
#include <echos/kprintf.h>
#include <echos/heap.h>
#include <echos/pmm.h>
#include <echos/vmm.h>

/* I/O port base from BAR0. */
static uint16_t io_base = 0;
static bool ready = false;
static uint8_t mac_address[6];

/* Virtqueues. */
static struct virtq_desc *rx_desc;
static struct virtq_avail *rx_avail;
static struct virtq_used *rx_used;
static struct virtq_desc *tx_desc;
static struct virtq_avail *tx_avail;
static struct virtq_used *tx_used;

static uint16_t tx_free_head = 0;
static uint16_t rx_last_used = 0;

/* Packet buffers. */
#define RX_BUF_SIZE 2048
#define TX_BUF_SIZE 2048
static uint8_t *rx_buffers[VIRTIO_NET_QUEUE_SIZE];
static uint8_t *tx_buffers[VIRTIO_NET_QUEUE_SIZE];

static void virtio_outb(uint16_t offset, uint8_t value) {
    outb(io_base + offset, value);
}

static void virtio_outw(uint16_t offset, uint16_t value) {
    outw(io_base + offset, value);
}

static void virtio_outl(uint16_t offset, uint32_t value) {
    outl(io_base + offset, value);
}

static uint8_t virtio_inb(uint16_t offset) {
    return inb(io_base + offset);
}

static uint16_t virtio_inw(uint16_t offset) {
    return inw(io_base + offset);
}

static uint32_t virtio_inl(uint16_t offset) {
    return inl(io_base + offset);
}

/* Allocate a contiguous page-aligned buffer for a virtqueue. */
static void *alloc_vq(uint64_t size) {
    uint64_t frames = (size + VMM_PAGE_SIZE - 1) / VMM_PAGE_SIZE;
    uint64_t base = 0;
    /* Simple: allocate frames and map them. For now, use heap. */
    void *ptr = kmalloc(size);
    if (ptr == NULL) return NULL;
    /* Zero the memory. */
    uint8_t *p = ptr;
    for (uint64_t i = 0; i < size; i++) p[i] = 0;
    return ptr;
}

static bool setup_virtqueue(uint16_t queue_idx, struct virtq_desc **desc,
                            struct virtq_avail **avail, struct virtq_used **used) {
    /* Select queue. */
    virtio_outw(VIRTIO_PCI_QUEUE_SEL, queue_idx);
    
    /* Check queue size. */
    uint16_t num = virtio_inw(VIRTIO_PCI_QUEUE_NUM);
    if (num == 0) {
        kprintf("VirtIO-net: queue %u not available\n", queue_idx);
        return false;
    }
    if (num > VIRTIO_NET_QUEUE_SIZE) num = VIRTIO_NET_QUEUE_SIZE;
    
    /* Calculate sizes. */
    uint64_t desc_size = num * sizeof(struct virtq_desc);
    uint64_t avail_size = sizeof(struct virtq_avail) + num * sizeof(uint16_t) + 2; /* +2 for used_event */
    uint64_t used_size = sizeof(struct virtq_used) + num * sizeof(struct virtq_used_elem) + 2; /* +2 for avail_event */
    
    /* Align to page. */
    uint64_t total = desc_size + avail_size + used_size;
    total = (total + VMM_PAGE_SIZE - 1) & ~(VMM_PAGE_SIZE - 1);
    
    void *mem = alloc_vq(total);
    if (mem == NULL) return false;
    
    *desc = mem;
    *avail = (struct virtq_avail *)((uint8_t *)mem + desc_size);
    /* Align avail to 2 bytes (already). */
    *used = (struct virtq_used *)((uint8_t *)mem + 
        ((desc_size + avail_size + VMM_PAGE_SIZE - 1) & ~(VMM_PAGE_SIZE - 1)));
    
    /* Set queue PFN. */
    uint64_t pfn = (uint64_t)mem / VMM_PAGE_SIZE;
    virtio_outl(VIRTIO_PCI_QUEUE_PFN, (uint32_t)pfn);
    
    return true;
}

bool virtio_net_init(void) {
    /* Find VirtIO-net PCI device. */
    const struct pci_device *dev = NULL;
    for (uint64_t i = 0; i < pci_device_count(); i++) {
        const struct pci_device *d = pci_device_at(i);
        if (d != NULL && d->vendor_id == VIRTIO_VENDOR_ID &&
            (d->device_id == VIRTIO_NET_DEVICE_ID_LEGACY ||
             d->device_id == VIRTIO_NET_DEVICE_ID_MODERN)) {
            dev = d;
            break;
        }
    }
    
    if (dev == NULL) {
        kprintf("VirtIO-net: no device found\n");
        return false;
    }
    
    /* Get I/O base from BAR0. */
    if (dev->bars[0].base == 0 || !dev->bars[0].is_io) {
        kprintf("VirtIO-net: BAR0 is not I/O\n");
        return false;
    }
    io_base = (uint16_t)dev->bars[0].base;
    
    /* Reset device. */
    virtio_outb(VIRTIO_PCI_STATUS, 0);
    
    /* Acknowledge. */
    virtio_outb(VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE);
    
    /* Driver. */
    virtio_outb(VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);
    
    /* Read features. */
    uint32_t features = virtio_inl(VIRTIO_PCI_HOST_FEATURES);
    
    /* Accept MAC feature. */
    uint32_t guest_features = 0;
    if (features & (1 << VIRTIO_NET_F_MAC)) {
        guest_features |= (1 << VIRTIO_NET_F_MAC);
    }
    virtio_outl(VIRTIO_PCI_GUEST_FEATURES, guest_features);
    
    /* Features OK. */
    virtio_outb(VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_FEATURES_OK);
    
    /* Read MAC address from config space. */
    if (features & (1 << VIRTIO_NET_F_MAC)) {
        for (int i = 0; i < 6; i++) {
            mac_address[i] = virtio_inb(VIRTIO_PCI_CONFIG + i);
        }
    }
    
    /* Setup queues. */
    if (!setup_virtqueue(0, &rx_desc, &rx_avail, &rx_used)) {
        kprintf("VirtIO-net: RX queue setup failed\n");
        return false;
    }
    if (!setup_virtqueue(1, &tx_desc, &tx_avail, &tx_used)) {
        kprintf("VirtIO-net: TX queue setup failed\n");
        return false;
    }
    
    /* Allocate RX buffers. */
    for (int i = 0; i < VIRTIO_NET_QUEUE_SIZE; i++) {
        rx_buffers[i] = kmalloc(RX_BUF_SIZE);
        if (rx_buffers[i] == NULL) {
            kprintf("VirtIO-net: out of memory for RX buffers\n");
            return false;
        }
    }
    
    /* Allocate TX buffers. */
    for (int i = 0; i < VIRTIO_NET_QUEUE_SIZE; i++) {
        tx_buffers[i] = kmalloc(TX_BUF_SIZE);
        if (tx_buffers[i] == NULL) {
            kprintf("VirtIO-net: out of memory for TX buffers\n");
            return false;
        }
    }
    
    /* Populate RX queue. */
    for (int i = 0; i < VIRTIO_NET_QUEUE_SIZE; i++) {
        rx_desc[i].addr = (uint64_t)rx_buffers[i];
        rx_desc[i].len = RX_BUF_SIZE;
        rx_desc[i].flags = VIRTQ_DESC_F_WRITE;
        rx_desc[i].next = 0;
        rx_avail->ring[i] = i;
    }
    rx_avail->idx = VIRTIO_NET_QUEUE_SIZE;
    
    /* Driver OK. */
    virtio_outb(VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                VIRTIO_STATUS_FEATURES_OK | VIRTIO_STATUS_DRIVER_OK);
    
    ready = true;
    kprintf("VirtIO-net: initialized, MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
            mac_address[0], mac_address[1], mac_address[2],
            mac_address[3], mac_address[4], mac_address[5]);
    return true;
}

bool virtio_net_ready(void) {
    return ready;
}

uint64_t virtio_net_mac(uint8_t *mac) {
    if (!ready || mac == NULL) return 0;
    for (int i = 0; i < 6; i++) mac[i] = mac_address[i];
    return 6;
}

int virtio_net_send(const void *data, uint64_t length) {
    if (!ready || data == NULL || length == 0 || length > TX_BUF_SIZE - VIRTIO_NET_HDR_SIZE) {
        return -1;
    }
    
    /* Find free descriptor. */
    uint16_t idx = tx_free_head;
    tx_free_head = (tx_free_head + 1) % VIRTIO_NET_QUEUE_SIZE;
    
    /* Setup descriptor. */
    struct virtio_net_hdr *hdr = (struct virtio_net_hdr *)tx_buffers[idx];
    hdr->flags = 0;
    hdr->gso_type = 0;
    hdr->hdr_len = 0;
    hdr->gso_size = 0;
    hdr->csum_start = 0;
    hdr->csum_offset = 0;
    
    /* Copy data after header. */
    uint8_t *buf = tx_buffers[idx] + VIRTIO_NET_HDR_SIZE;
    const uint8_t *src = data;
    for (uint64_t i = 0; i < length; i++) buf[i] = src[i];
    
    tx_desc[idx].addr = (uint64_t)tx_buffers[idx];
    tx_desc[idx].len = VIRTIO_NET_HDR_SIZE + (uint32_t)length;
    tx_desc[idx].flags = 0;
    tx_desc[idx].next = 0;
    
    /* Add to available ring. */
    tx_avail->ring[tx_avail->idx % VIRTIO_NET_QUEUE_SIZE] = idx;
    __sync_synchronize();
    tx_avail->idx++;
    __sync_synchronize();
    
    /* Notify. */
    virtio_outw(VIRTIO_PCI_QUEUE_NOTIFY, 1);
    
    return (int)length;
}

int virtio_net_recv(void *buffer, uint64_t max_length) {
    if (!ready || buffer == NULL || max_length == 0) {
        return -1;
    }
    
    /* Check if any packets received. */
    if (rx_used->idx == rx_last_used) {
        return 0; /* No new packets. */
    }
    
    uint16_t desc_idx = rx_used->ring[rx_last_used % VIRTIO_NET_QUEUE_SIZE].id;
    uint32_t len = rx_used->ring[rx_last_used % VIRTIO_NET_QUEUE_SIZE].len;
    rx_last_used++;
    
    /* Skip VirtIO header. */
    uint64_t data_len = len - VIRTIO_NET_HDR_SIZE;
    if (data_len > max_length) data_len = max_length;
    
    uint8_t *src = rx_buffers[desc_idx] + VIRTIO_NET_HDR_SIZE;
    uint8_t *dst = buffer;
    for (uint64_t i = 0; i < data_len; i++) dst[i] = src[i];
    
    /* Return buffer to RX queue. */
    rx_desc[desc_idx].addr = (uint64_t)rx_buffers[desc_idx];
    rx_desc[desc_idx].len = RX_BUF_SIZE;
    rx_desc[desc_idx].flags = VIRTQ_DESC_F_WRITE;
    rx_avail->ring[rx_avail->idx % VIRTIO_NET_QUEUE_SIZE] = desc_idx;
    __sync_synchronize();
    rx_avail->idx++;
    __sync_synchronize();
    
    return (int)data_len;
}

void virtio_net_poll(void) {
    if (!ready) return;
    /* Process used ring updates. */
    while (rx_used->idx != rx_last_used) {
        /* Packets available; user should call recv. */
        break;
    }
}
