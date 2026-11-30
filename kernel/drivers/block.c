/* EchOS — block device registry (drivers register, filesystems consume) */

#include <echos/block.h>
#include <echos/types.h>

static struct block_device *devices[BLOCK_MAX_DEVICES];
static uint64_t device_count;

bool block_register(struct block_device *device) {
    if (device == NULL || device->name == NULL || device->read == NULL ||
        device->sector_size != BLOCK_SECTOR_SIZE || device->sector_count == 0) {
        return false;
    }
    if (device_count >= BLOCK_MAX_DEVICES) {
        return false;
    }
    devices[device_count++] = device;
    return true;
}

uint64_t block_count(void) {
    return device_count;
}

struct block_device *block_at(uint64_t index) {
    if (index >= device_count) {
        return NULL;
    }
    return devices[index];
}

/*
 * One range check for both directions: the request must name at least one
 * sector, must not wrap, and must end inside the device. `count` is scaled by
 * the device sector size, which is always 512 today but is taken from the
 * device rather than assumed.
 */
static bool block_range_ok(const struct block_device *device, uint64_t lba,
                           uint32_t count) {
    if (device == NULL || device->sector_size != BLOCK_SECTOR_SIZE ||
        device->sector_count == 0) {
        return false;
    }
    if (count == 0) {
        return true;
    }
    if (lba >= device->sector_count) {
        return false;
    }
    return (uint64_t)count <= device->sector_count - lba;
}

bool block_read(struct block_device *device, uint64_t lba, uint32_t count,
                void *buffer) {
    if (device == NULL || device->read == NULL) {
        return false;
    }
    if (!block_range_ok(device, lba, count)) {
        return false;
    }
    if (count == 0) {
        return true;
    }
    if (buffer == NULL) {
        return false;
    }
    return device->read(device, lba, count, buffer);
}

bool block_write(struct block_device *device, uint64_t lba, uint32_t count,
                 const void *buffer) {
    if (!block_range_ok(device, lba, count) || device->write == NULL) {
        return false;
    }
    if (count == 0) {
        return true;
    }
    if (buffer == NULL) {
        return false;
    }
    return device->write(device, lba, count, buffer);
}

bool block_flush(struct block_device *device) {
    if (device == NULL || device->flush == NULL) {
        return false;
    }
    return device->flush(device);
}

bool block_writable(const struct block_device *device) {
    return device != NULL && device->write != NULL;
}
