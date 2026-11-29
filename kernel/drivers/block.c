/* EchOS — block device registry (drivers register, filesystems consume) */

#include <echos/block.h>
#include <echos/types.h>

static struct block_device *devices[BLOCK_MAX_DEVICES];
static uint64_t device_count;

bool block_register(struct block_device *device) {
    if (device == NULL || device->name == NULL || device->read == NULL ||
        device->sector_size == 0 || device->sector_count == 0) {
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
