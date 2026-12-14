/* One active Ethernet interface. Drivers retain ownership of all DMA buffers. */
#ifndef ECHOS_NIC_H
#define ECHOS_NIC_H

#include <echos/types.h>
#include <echos/abi.h>

struct nic_stats {
    uint64_t tx_packets, tx_errors, tx_busy, tx_reclaimed;
    uint64_t rx_packets, rx_dropped, rx_truncated, rx_descriptors;
};

struct nic_driver {
    uint8_t kind;
    bool (*init)(void);
    bool (*link_up)(void);
    uint64_t (*mac)(uint8_t *mac);
    int (*send)(const void *data, uint64_t length);
    int (*recv)(void *buffer, uint64_t capacity);
    const struct nic_stats *stats;
};

extern const struct nic_driver virtio_nic, e1000_nic;
extern const struct nic_driver *nic;

#endif
