/* EchOS — FAT32 filesystem driver (read-only) */
#ifndef ECHOS_FAT32_H
#define ECHOS_FAT32_H

#include <echos/types.h>
#include <echos/vfs.h>

struct block_device;

struct fat32_volume {
    struct block_device *device;
    uint32_t bytes_per_sector;
    uint32_t sectors_per_cluster;
    uint32_t cluster_bytes;
    uint32_t reserved_sectors;
    uint32_t fat_sectors;
    uint32_t fat_count;
    uint32_t data_start; /* first sector of the data region */
    uint32_t cluster_count;
    uint32_t root_cluster;
    char label[12];
};

/* Parse and validate the BPB of a FAT32 volume. */
bool fat32_mount(struct fat32_volume *volume, struct block_device *device);

/* VFS operations implemented by this filesystem. */
const struct vfs_ops *fat32_vfs_ops(void);

#endif /* ECHOS_FAT32_H */
