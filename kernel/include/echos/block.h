/* EchOS — block device abstraction */
#ifndef ECHOS_BLOCK_H
#define ECHOS_BLOCK_H

#include <echos/types.h>

#define BLOCK_SECTOR_SIZE 512
#define BLOCK_MAX_DEVICES 8

struct block_device;

/* Read `count` 512-byte sectors starting at `lba` into `buffer`. */
typedef bool (*block_read_fn)(struct block_device *device, uint64_t lba,
                              uint32_t count, void *buffer);

struct block_device {
    const char *name;
    uint64_t sector_count;
    uint32_t sector_size;
    block_read_fn read;
    void *driver_data;
};

/* Register a driver-owned, statically allocated device. */
bool block_register(struct block_device *device);

uint64_t block_count(void);
struct block_device *block_at(uint64_t index);

#endif /* ECHOS_BLOCK_H */
