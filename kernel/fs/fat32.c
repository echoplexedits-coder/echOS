/*
 * EchOS — FAT32, read-only.
 *
 * The driver parses the BPB, follows the FAT cluster chains, and walks
 * directory entries matching either the 8.3 short name or the long file name.
 * Long names matter now that programs are real files: FAULTTEST.ELF does not
 * fit in 8.3, and renaming a program to fit a legacy limit would be a worse
 * filesystem than decoding the entries the format already has.
 *
 * The LFN decoder validates the checksum that ties a long name to its short
 * entry; a mangled chain is ignored rather than trusted, so a corrupt
 * directory can never make the driver return the wrong file. It also checks
 * the sequence numbers, so the parts are only assembled in order.
 *
 * It exposes the generic VFS operations, so callers never see clusters.
 *
 * Reads go through the block device one sector at a time into a static
 * cluster buffer. That is deliberately simple: correctness over throughput is
 * the right trade for a boot-time filesystem, and the block layer accepts
 * exactly one sector per command anyway.
 */

#include <echos/fat32.h>
#include <echos/vfs.h>
#include <echos/block.h>
#include <echos/types.h>

#define FAT32_EOC 0x0FFFFFF8u
#define FAT32_MASK 0x0FFFFFFFu
#define FAT32_MAX_CLUSTER_BYTES 32768u
#define FAT32_NAME_LENGTH 11
#define FAT32_LFN_CHARS 260 /* 20 entries x 13 UTF-16 code units, FAT32 max */
#define FAT32_LFN_ATTR 0x0F
#define FAT32_LFN_LAST 0x40

struct fat32_raw_dir_entry {
    uint8_t name[8];
    uint8_t extension[3];
    uint8_t attributes;
    uint8_t reserved;
    uint8_t creation_tenths;
    uint16_t creation_time;
    uint16_t creation_date;
    uint16_t access_date;
    uint16_t cluster_high;
    uint16_t modification_time;
    uint16_t modification_date;
    uint16_t cluster_low;
    uint32_t size;
} __attribute__((packed));

static uint8_t cluster_buffer[FAT32_MAX_CLUSTER_BYTES] __attribute__((aligned(16)));
static uint8_t sector_buffer[512] __attribute__((aligned(16)));

/*
 * Long-name assembly state. Static because a directory walk is not re-entrant
 * on this filesystem: vfs lookups happen with interrupts disabled or from a
 * single kernel thread, and a lookup never calls back into itself.
 */
static char lfn_name[FAT32_LFN_CHARS];
static bool lfn_active;
static uint8_t lfn_next_sequence;
static uint8_t lfn_checksum;

static uint16_t read_u16(const uint8_t *data, uint32_t offset) {
    return (uint16_t)(data[offset] | ((uint16_t)data[offset + 1] << 8));
}

static uint32_t read_u32(const uint8_t *data, uint32_t offset) {
    return (uint32_t)data[offset] | ((uint32_t)data[offset + 1] << 8) |
           ((uint32_t)data[offset + 2] << 16) |
           ((uint32_t)data[offset + 3] << 24);
}

static char upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static bool name_equal(const char *left, const char *right) {
    while (*left != '\0' && *right != '\0') {
        if (upper(*left) != upper(*right)) {
            return false;
        }
        left++;
        right++;
    }
    return *left == '\0' && *right == '\0';
}

static void copy_string(char *destination, const char *source, size_t max) {
    size_t i = 0;
    while (source[i] != '\0' && i + 1 < max) {
        destination[i] = source[i];
        i++;
    }
    destination[i] = '\0';
}

static bool read_sector(struct fat32_volume *volume, uint32_t sector,
                        void *buffer) {
    return volume->device->read(volume->device, sector, 1, buffer);
}

static bool read_cluster(struct fat32_volume *volume, uint32_t cluster) {
    if (cluster < 2 || cluster >= volume->cluster_count + 2) {
        return false;
    }
    uint64_t lba = volume->data_start +
                   (uint64_t)(cluster - 2) * volume->sectors_per_cluster;
    return volume->device->read(volume->device, lba,
                                volume->sectors_per_cluster, cluster_buffer);
}

static uint32_t next_cluster(struct fat32_volume *volume, uint32_t cluster) {
    if (cluster < 2 || cluster >= volume->cluster_count + 2) {
        return 0;
    }
    uint32_t offset = cluster * 4;
    uint32_t sector = volume->reserved_sectors + offset / 512;
    uint32_t index = (offset % 512) / 4;

    if (!read_sector(volume, sector, sector_buffer)) {
        return 0;
    }
    return read_u32(sector_buffer, index * 4) & FAT32_MASK;
}

static void trim_label(char *destination, const uint8_t *source) {
    size_t length = FAT32_NAME_LENGTH;
    while (length > 0 && source[length - 1] == ' ') {
        length--;
    }
    for (size_t i = 0; i < length; i++) {
        destination[i] = (char)source[i];
    }
    destination[length] = '\0';
}

bool fat32_mount(struct fat32_volume *volume, struct block_device *device) {
    if (volume == NULL || device == NULL ||
        device->sector_size != BLOCK_SECTOR_SIZE) {
        return false;
    }

    uint8_t boot[512];
    if (!device->read(device, 0, 1, boot)) {
        return false;
    }
    if (boot[0] != 0xEB && boot[0] != 0xE9) {
        return false; /* no x86 jump instruction */
    }
    if (boot[510] != 0x55 || boot[511] != 0xAA) {
        return false;
    }

    uint32_t bytes_per_sector = read_u16(boot, 11);
    uint32_t sectors_per_cluster = boot[13];
    uint32_t reserved = read_u16(boot, 14);
    uint32_t fat_count = boot[16];
    uint32_t root_entries = read_u16(boot, 17);
    uint32_t total16 = read_u16(boot, 19);
    uint32_t fat_size16 = read_u16(boot, 22);
    uint32_t total32 = read_u32(boot, 32);
    uint32_t fat_size32 = read_u32(boot, 36);
    uint32_t root_cluster = read_u32(boot, 44);

    /*
     * FAT32 is identified by a zero 16-bit FAT size and zero root-directory
     * entry count; the root is a cluster chain, not a fixed area.
     */
    if (bytes_per_sector != BLOCK_SECTOR_SIZE || fat_size16 != 0 ||
        root_entries != 0) {
        return false;
    }
    if (sectors_per_cluster == 0 ||
        (sectors_per_cluster & (sectors_per_cluster - 1)) != 0 ||
        sectors_per_cluster > 64) {
        return false;
    }
    if (reserved == 0 || fat_count == 0 || fat_size32 == 0 ||
        root_cluster < 2) {
        return false;
    }

    uint32_t total_sectors = total16 != 0 ? total16 : total32;
    uint64_t fat_area = (uint64_t)fat_count * fat_size32;
    if (total_sectors == 0 ||
        (uint64_t)reserved + fat_area >= total_sectors) {
        return false;
    }

    uint64_t data_sectors = total_sectors - reserved - fat_area;
    uint64_t cluster_count = data_sectors / sectors_per_cluster;
    if (cluster_count == 0 || cluster_count > 0x0FFFFFF5u) {
        return false;
    }

    volume->device = device;
    volume->bytes_per_sector = bytes_per_sector;
    volume->sectors_per_cluster = sectors_per_cluster;
    volume->cluster_bytes = sectors_per_cluster * bytes_per_sector;
    volume->reserved_sectors = reserved;
    volume->fat_sectors = fat_size32;
    volume->fat_count = fat_count;
    volume->data_start = reserved + fat_count * fat_size32;
    volume->cluster_count = (uint32_t)cluster_count;
    volume->root_cluster = root_cluster;
    trim_label(volume->label, &boot[71]);
    return true;
}

static void entry_name(const struct fat32_raw_dir_entry *entry, char *name) {
    size_t length = 0;
    for (uint32_t i = 0; i < 8; i++) {
        if (entry->name[i] != ' ') {
            name[length++] = (char)entry->name[i];
        }
    }
    if (entry->extension[0] != ' ') {
        name[length++] = '.';
        for (uint32_t i = 0; i < 3; i++) {
            if (entry->extension[i] != ' ') {
                name[length++] = (char)entry->extension[i];
            }
        }
    }
    name[length] = '\0';
}

static bool fat32_root(void *fs, struct vfs_node *node) {
    struct fat32_volume *volume = fs;
    copy_string(node->name, "/", VFS_NAME_MAX);
    node->type = VFS_NODE_DIRECTORY;
    node->size = 0;
    node->cookie = volume->root_cluster;
    node->fs = volume;
    node->ops = fat32_vfs_ops();
    return true;
}

/*
 * The checksum in a long-name entry is computed over the 11 raw bytes of the
 * short name it belongs to. Verifying it is what makes it safe to accept a
 * long name: without it a stale or hostile chain could label one file as
 * another.
 */
static uint8_t short_name_checksum(const struct fat32_raw_dir_entry *entry) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < FAT32_NAME_LENGTH; i++) {
        uint8_t byte = (i < 8) ? entry->name[i] : entry->extension[i - 8];
        sum = (uint8_t)(((sum & 1) != 0 ? 0x80 : 0) + (sum >> 1) + byte);
    }
    return sum;
}

/* One UTF-16 code unit of a long name; non-ASCII becomes '_' (the VFS is
 * byte-oriented and every EchOS file name is ASCII). */
static void lfn_put(uint32_t index, uint16_t code_unit) {
    if (index >= FAT32_LFN_CHARS) {
        return;
    }
    lfn_name[index] = (code_unit == 0) ? '\0'
                                       : (char)(code_unit < 0x80 ? code_unit
                                                                 : '_');
}

static uint16_t lfn_code_unit(const struct fat32_raw_dir_entry *entry,
                              uint32_t slot) {
    static const uint32_t first = 1;
    static const uint32_t second = 14;
    static const uint32_t third = 28;
    const uint8_t *raw = (const uint8_t *)entry;
    if (slot < 5) {
        return read_u16(raw, first + slot * 2);
    }
    if (slot < 11) {
        return read_u16(raw, second + (slot - 5) * 2);
    }
    return read_u16(raw, third + (slot - 11) * 2);
}

/* Store the 13 characters a long-name entry carries, at their place in the
 * name. Entry `n` (1-based, counted from the end) holds characters
 * (n-1)*13 .. n*13-1. */
static void lfn_store(uint8_t sequence, const struct fat32_raw_dir_entry *entry) {
    uint32_t base = (uint32_t)(sequence - 1) * 13;
    for (uint32_t slot = 0; slot < 13; slot++) {
        lfn_put(base + slot, lfn_code_unit(entry, slot));
    }
}

static void lfn_reset(void) {
    lfn_active = false;
    lfn_next_sequence = 0;
    lfn_checksum = 0;
    for (uint32_t i = 0; i < FAT32_LFN_CHARS; i++) {
        lfn_name[i] = '\0';
    }
}

/*
 * True once every part has arrived: the chain is built from the back, and
 * lfn_next_sequence counts down to 0 after the part numbered 1 is stored.
 */
static bool lfn_complete(void) {
    return lfn_active && lfn_next_sequence == 0;
}

static bool fat32_lookup(void *fs, const struct vfs_node *parent,
                         const char *name, struct vfs_node *node) {
    struct fat32_volume *volume = fs;
    if (parent->type != VFS_NODE_DIRECTORY) {
        return false;
    }

    uint32_t cluster = (uint32_t)parent->cookie;
    uint32_t guard = 0;
    lfn_reset();

    while (cluster >= 2 && cluster < volume->cluster_count + 2 &&
           guard++ < volume->cluster_count) {
        if (!read_cluster(volume, cluster)) {
            return false;
        }

        uint32_t entries = volume->cluster_bytes / 32;
        for (uint32_t i = 0; i < entries; i++) {
            const struct fat32_raw_dir_entry *entry =
                (const struct fat32_raw_dir_entry *)(cluster_buffer + i * 32);

            if (entry->name[0] == 0x00) {
                return false; /* end of directory */
            }
            if (entry->name[0] == 0xE5) {
                lfn_reset(); /* a deleted entry breaks any chain */
                continue;
            }
            if (entry->attributes == FAT32_LFN_ATTR) {
                uint8_t order = entry->name[0];
                uint8_t sequence = (uint8_t)(order & 0x1F);
                if ((order & FAT32_LFN_LAST) != 0) {
                    /*
                     * The last part comes first in the directory: it carries
                     * the total entry count and the checksum of the short name
                     * the whole chain belongs to.
                     */
                    if (sequence == 0 ||
                        (uint32_t)sequence * 13 > FAT32_LFN_CHARS) {
                        lfn_reset();
                        continue;
                    }
                    lfn_reset();
                    lfn_active = true;
                    lfn_next_sequence = sequence;
                    /*
                     * Byte 13 of the entry: the checksum of the short name.
                     * In a short entry the same byte is the creation-time
                     * tenths field, which is why it is named that way in the
                     * shared structure.
                     */
                    lfn_checksum = entry->creation_tenths;
                    lfn_store(sequence, entry);
                    lfn_next_sequence = (uint8_t)(sequence - 1);
                } else if (lfn_active && sequence != 0 &&
                           sequence == lfn_next_sequence) {
                    lfn_store(sequence, entry);
                    lfn_next_sequence = (uint8_t)(sequence - 1);
                } else {
                    lfn_reset(); /* out of order: do not trust the pieces */
                }
                continue;
            }
            if ((entry->attributes & 0x08) != 0) {
                lfn_reset();
                continue; /* volume label */
            }

            char candidate[13];
            entry_name(entry, candidate);
            bool long_name_ok =
                lfn_complete() &&
                short_name_checksum(entry) == lfn_checksum;
            const char *matched = NULL;
            if (candidate[0] != '.') {
                if (long_name_ok && name_equal(lfn_name, name)) {
                    matched = lfn_name;
                } else if (name_equal(candidate, name)) {
                    matched = candidate; /* the short name always works */
                }
            }
            if (matched == NULL) {
                lfn_reset();
                continue;
            }

            copy_string(node->name, matched, VFS_NAME_MAX);
            node->type = (entry->attributes & 0x10) != 0
                             ? VFS_NODE_DIRECTORY
                             : VFS_NODE_FILE;
            node->size = node->type == VFS_NODE_FILE ? entry->size : 0;
            node->cookie = (uint32_t)entry->cluster_low |
                           ((uint32_t)entry->cluster_high << 16);
            node->fs = volume;
            node->ops = fat32_vfs_ops();
            return true;
        }

        cluster = next_cluster(volume, cluster);
    }
    return false;
}

static bool fat32_read(void *fs, const struct vfs_node *node, uint64_t offset,
                       void *buffer, size_t length, size_t *bytes_read) {
    struct fat32_volume *volume = fs;
    if (node->type != VFS_NODE_FILE || node->cookie < 2) {
        return false;
    }
    if (offset >= node->size) {
        *bytes_read = 0;
        return true;
    }
    if (length > node->size - offset) {
        length = (size_t)(node->size - offset);
    }

    uint32_t cluster = (uint32_t)node->cookie;
    uint64_t skip = offset / volume->cluster_bytes;
    while (skip > 0) {
        cluster = next_cluster(volume, cluster);
        if (cluster < 2 || cluster >= volume->cluster_count + 2) {
            return false;
        }
        skip--;
    }

    uint8_t *output = buffer;
    size_t done = 0;
    uint32_t within = (uint32_t)(offset % volume->cluster_bytes);

    while (done < length) {
        if (!read_cluster(volume, cluster)) {
            return false;
        }
        size_t chunk = volume->cluster_bytes - within;
        if (chunk > length - done) {
            chunk = length - done;
        }
        for (size_t i = 0; i < chunk; i++) {
            output[done + i] = cluster_buffer[within + i];
        }
        done += chunk;
        within = 0;

        if (done < length) {
            cluster = next_cluster(volume, cluster);
            if (cluster < 2 || cluster >= volume->cluster_count + 2) {
                return false;
            }
        }
    }

    *bytes_read = length;
    return true;
}

/*
 * Enumerate a directory by index.
 *
 * The walk always starts at the first cluster, so the result depends only on
 * the directory's contents and not on earlier calls: a caller can restart at
 * index 0 and see exactly the same sequence. LFN entries are assembled with
 * the same checksum-validated decoder lookup() uses, so ls and open agree on
 * every name. "." and ".." are not reported; a caller that wants to show them
 * knows its own path.
 */
static bool fat32_readdir(void *fs, const struct vfs_node *directory,
                          uint64_t index, struct vfs_dirent *entry) {
    struct fat32_volume *volume = fs;
    if (directory->type != VFS_NODE_DIRECTORY || entry == NULL) {
        return false;
    }

    uint32_t cluster = (uint32_t)directory->cookie;
    uint32_t guard = 0;
    uint64_t seen = 0;
    lfn_reset();

    while (cluster >= 2 && cluster < volume->cluster_count + 2 &&
           guard++ < volume->cluster_count) {
        if (!read_cluster(volume, cluster)) {
            return false;
        }

        uint32_t entries = volume->cluster_bytes / 32;
        for (uint32_t i = 0; i < entries; i++) {
            const struct fat32_raw_dir_entry *raw =
                (const struct fat32_raw_dir_entry *)(cluster_buffer + i * 32);

            if (raw->name[0] == 0x00) {
                return false; /* end of directory */
            }
            if (raw->name[0] == 0xE5) {
                lfn_reset();
                continue;
            }
            if (raw->attributes == FAT32_LFN_ATTR) {
                uint8_t order = raw->name[0];
                uint8_t sequence = (uint8_t)(order & 0x1F);
                if ((order & FAT32_LFN_LAST) != 0) {
                    if (sequence == 0 ||
                        (uint32_t)sequence * 13 > FAT32_LFN_CHARS) {
                        lfn_reset();
                        continue;
                    }
                    lfn_reset();
                    lfn_active = true;
                    lfn_checksum = raw->creation_tenths;
                    lfn_store(sequence, raw);
                    lfn_next_sequence = (uint8_t)(sequence - 1);
                } else if (lfn_active && sequence != 0 &&
                           sequence == lfn_next_sequence) {
                    lfn_store(sequence, raw);
                    lfn_next_sequence = (uint8_t)(sequence - 1);
                } else {
                    lfn_reset();
                }
                continue;
            }
            if ((raw->attributes & 0x08) != 0) {
                lfn_reset();
                continue; /* volume label */
            }

            char short_name[13];
            entry_name(raw, short_name);
            if (short_name[0] == '.') {
                lfn_reset();
                continue; /* "." and ".." */
            }

            const char *name = short_name;
            if (lfn_complete() && short_name_checksum(raw) == lfn_checksum) {
                name = lfn_name;
            }

            if (seen == index) {
                copy_string(entry->name, name, VFS_NAME_MAX);
                entry->type = (raw->attributes & 0x10) != 0
                                  ? VFS_NODE_DIRECTORY
                                  : VFS_NODE_FILE;
                entry->size = entry->type == VFS_NODE_FILE ? raw->size : 0;
                entry->cookie = (uint32_t)raw->cluster_low |
                                ((uint32_t)raw->cluster_high << 16);
                return true;
            }
            seen++;
            lfn_reset();
        }

        cluster = next_cluster(volume, cluster);
    }
    return false;
}

static const struct vfs_ops fat32_ops = {
    .root = fat32_root,
    .lookup = fat32_lookup,
    .read = fat32_read,
    .readdir = fat32_readdir,
};

const struct vfs_ops *fat32_vfs_ops(void) {
    return &fat32_ops;
}
