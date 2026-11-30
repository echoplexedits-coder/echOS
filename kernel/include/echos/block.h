/* EchOS — block device abstraction */
#ifndef ECHOS_BLOCK_H
#define ECHOS_BLOCK_H

#include <echos/types.h>

#define BLOCK_SECTOR_SIZE 512
#define BLOCK_MAX_DEVICES 8

struct block_device;

/*
 * Read or write `count` 512-byte sectors starting at `lba`, through `buffer`.
 * A driver returns false when the request was refused (out of range, bad
 * buffer) or when the device reported an error; it never returns true for a
 * request it did not carry out.
 */
typedef bool (*block_read_fn)(struct block_device *device, uint64_t lba,
                              uint32_t count, void *buffer);
typedef bool (*block_write_fn)(struct block_device *device, uint64_t lba,
                               uint32_t count, const void *buffer);

/*
 * Ask the device to write its own volatile cache to the medium. Optional: a
 * driver that has no cache, or no way to flush one, leaves this NULL and
 * block_flush() reports `false` -- it never pretends the data is durable.
 */
typedef bool (*block_flush_fn)(struct block_device *device);

struct block_device {
    const char *name;
    uint64_t sector_count;
    uint32_t sector_size;
    block_read_fn read;
    block_write_fn write; /* NULL: read-only device */
    block_flush_fn flush; /* NULL: no cache flush command */
    void *driver_data;
};

/*
 * Durability contract, which callers must not overstate:
 *
 *   - a successful block_write() means every sector was accepted by the
 *     device (the driver's command completed without an error bit). The
 *     driver itself keeps no write-back cache, so for the AHCI driver this
 *     means the data is in the drive's cache or on the medium;
 *   - block_flush() returning true means the device reported that its cache
 *     was written out. It returns false when the device has no flush
 *     command, so a filesystem that wants durability must treat false as
 *     "unknown", not as success.
 */

/* Register a driver-owned, statically allocated device. */
bool block_register(struct block_device *device);

uint64_t block_count(void);
struct block_device *block_at(uint64_t index);

/*
 * Checked request wrappers. Both validate the sector size, the buffer and the
 * whole `[lba, lba + count)` range against the device's capacity before the
 * driver is called, so no driver has to be trusted with an out-of-range
 * request. A zero-sector request is a successful no-op.
 */
bool block_read(struct block_device *device, uint64_t lba, uint32_t count,
                void *buffer);
bool block_write(struct block_device *device, uint64_t lba, uint32_t count,
                 const void *buffer);
bool block_flush(struct block_device *device);

/* True when the device accepts writes. */
bool block_writable(const struct block_device *device);

#endif /* ECHOS_BLOCK_H */
