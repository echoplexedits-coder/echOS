/* EchOS — FAT32 filesystem driver (read/write) */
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

    /* Write support. */
    bool writable;          /* the block device accepts writes          */
    uint32_t fsinfo_sector; /* 0 when the volume has no FSInfo sector   */
    uint32_t next_free_hint;/* advisory, validated before every use     */
    uint32_t free_clusters; /* advisory; FAT32_FREE_UNKNOWN when unsure */
    uint32_t allocated_runs;/* diagnostics: clusters handed out so far  */
};

#define FAT32_FREE_UNKNOWN 0xFFFFFFFFu

/* Parse and validate the BPB of a FAT32 volume. */
bool fat32_mount(struct fat32_volume *volume, struct block_device *device);

/* VFS operations implemented by this filesystem. */
const struct vfs_ops *fat32_vfs_ops(void);

/* Free clusters as the driver believes them (FSInfo, kept up to date). */
uint32_t fat32_free_clusters(const struct fat32_volume *volume);

/*
 * Write the volume's dirty state (the block device's cache) out. Returns true
 * when the device confirmed the flush, or when the device has no cache at all;
 * false when a flush was attempted and failed.
 */
bool fat32_sync(struct fat32_volume *volume);

#endif /* ECHOS_FAT32_H */
