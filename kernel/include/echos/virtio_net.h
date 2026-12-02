/* EchOS — VirtIO network device driver (PCI, legacy I/O interface). */

#ifndef ECHOS_VIRTIO_NET_H
#define ECHOS_VIRTIO_NET_H

#include <echos/types.h>
#include <echos/pci.h>

/* VirtIO PCI vendor/device IDs. */
#define VIRTIO_VENDOR_ID 0x1AF4
#define VIRTIO_NET_DEVICE_ID_LEGACY 0x1000
#define VIRTIO_NET_DEVICE_ID_MODERN 0x1041

/* VirtIO common configuration (legacy I/O). */
#define VIRTIO_PCI_HOST_FEATURES 0x00
#define VIRTIO_PCI_GUEST_FEATURES 0x04
#define VIRTIO_PCI_QUEUE_PFN 0x08
#define VIRTIO_PCI_QUEUE_NUM 0x0C
#define VIRTIO_PCI_QUEUE_SEL 0x0E
#define VIRTIO_PCI_QUEUE_NOTIFY 0x10
#define VIRTIO_PCI_STATUS 0x12
#define VIRTIO_PCI_ISR 0x13
#define VIRTIO_PCI_CONFIG 0x14

/* VirtIO status bits. */
#define VIRTIO_STATUS_ACKNOWLEDGE 1
#define VIRTIO_STATUS_DRIVER 2
#define VIRTIO_STATUS_DRIVER_OK 4
#define VIRTIO_STATUS_FEATURES_OK 8
#define VIRTIO_STATUS_FAILED 128

/* VirtIO-net feature bits (VirtIO 1.2, section 5.1.3). */
#define VIRTIO_NET_F_MAC 5
#define VIRTIO_NET_F_STATUS 16
#define VIRTIO_NET_F_CTRL_VQ 17
#define VIRTIO_NET_F_MRG_RXBUF 15
#define VIRTIO_NET_S_LINK_UP 1

/* Virtqueue descriptor. */
struct virtq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} __attribute__((packed));

#define VIRTQ_DESC_F_NEXT 1
#define VIRTQ_DESC_F_WRITE 2
#define VIRTQ_DESC_F_INDIRECT 4

/* Virtqueue available ring. */
struct virtq_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[];
} __attribute__((packed));

/* Virtqueue used ring. */
struct virtq_used_elem {
    uint32_t id;
    uint32_t len;
} __attribute__((packed));

struct virtq_used {
    uint16_t flags;
    uint16_t idx;
    struct virtq_used_elem ring[];
} __attribute__((packed));

/* VirtIO-net header (legacy: no num_buffers field). */
struct virtio_net_hdr {
    uint8_t flags;
    uint8_t gso_type;
    uint16_t hdr_len;
    uint16_t gso_size;
    uint16_t csum_start;
    uint16_t csum_offset;
} __attribute__((packed));

#define VIRTIO_NET_HDR_SIZE sizeof(struct virtio_net_hdr)

/* Number of descriptors the driver keeps in flight. The device's queue may be
 * larger; unused descriptors are simply never published. */
#define VIRTIO_NET_QUEUE_SIZE 8

/* Ring memory per queue. A 256-entry queue needs 4 KiB of descriptors plus
 * ~2.6 KiB of rings, so 16 KiB is enough for the largest legacy queue and
 * leaves the used ring page-aligned-safe. */
#define VIRTIO_NET_RING_BYTES 16384ULL

/* Driver statistics. */
struct virtio_net_stats {
    uint64_t tx_packets;
    uint64_t tx_errors;
    uint64_t tx_busy;
    uint64_t tx_reclaimed;
    uint64_t rx_packets;
    uint64_t rx_dropped;
    uint64_t rx_truncated;
};

/* Network device interface. */
bool virtio_net_init(void);
bool virtio_net_ready(void);
bool virtio_net_link_up(void);
uint64_t virtio_net_mac(uint8_t *mac);
int virtio_net_send(const void *data, uint64_t length);
int virtio_net_recv(void *buffer, uint64_t max_length);
const struct virtio_net_stats *virtio_net_get_stats(void);
void virtio_net_poll(void);

#endif /* ECHOS_VIRTIO_NET_H */
