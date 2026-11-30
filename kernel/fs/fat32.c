/*
 * EchOS — FAT32, read/write.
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
 * Writes go through the same path backwards. A new entry is written as a
 * checked LFN chain plus a short entry whose checksum the chain names; a
 * created long name always gets a unique 8.3 alias (NAME~1.EXT) because the
 * alias is what the checksum covers and what a non-LFN reader will see.
 *
 * Every mutating operation runs under one spinlock. The lock is taken with
 * interrupts disabled, the disk is polled (never blocking), and no operation
 * sleeps while holding it, so the whole filesystem is serialised without
 * relying on the single-CPU property of the kernel. The static cluster and
 * sector buffers are shared by every operation, which is the second reason
 * the lock exists.
 *
 * Durability: a mutation writes data clusters first, then the FAT, then the
 * directory entry, then flushes the device cache. There is no journal, so a
 * power loss between those steps can leave a lost cluster chain or a dangling
 * long-name entry. The ordering is chosen so the worst case is leaked space,
 * not a live file pointing at freed or partially written clusters.
 */

#include <echos/fat32.h>
#include <echos/vfs.h>
#include <echos/block.h>
#include <echos/abi.h>
#include <echos/sync.h>
#include <echos/types.h>

#define FAT32_EOC 0x0FFFFFF8u
#define FAT32_EOC_MARK 0x0FFFFFFFu
#define FAT32_BAD 0x0FFFFFF7u
#define FAT32_MASK 0x0FFFFFFFu
#define FAT32_MAX_CLUSTER_BYTES 32768u
#define FAT32_NAME_LENGTH 11
#define FAT32_LFN_CHARS 260 /* 20 entries x 13 UTF-16 code units, FAT32 max */
#define FAT32_LFN_ATTR 0x0F
#define FAT32_LFN_LAST 0x40
#define FAT32_ATTR_DIRECTORY 0x10
#define FAT32_ATTR_VOLUME 0x08
#define FAT32_ATTR_ARCHIVE 0x20
#define FAT32_DIR_ENTRY 32
#define FAT32_FSINFO_LEAD 0x41615252u
#define FAT32_FSINFO_MID 0x61417272u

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

static uint8_t cluster_buffer[FAT32_MAX_CLUSTER_BYTES]
    __attribute__((aligned(16)));
static uint8_t sector_buffer[512] __attribute__((aligned(16)));

/*
 * Long-name assembly state. Static because a directory walk is not re-entrant
 * on this filesystem, and every walk runs under fs_lock.
 */
static char lfn_name[FAT32_LFN_CHARS];
static bool lfn_active;
static uint8_t lfn_next_sequence;
static uint8_t lfn_checksum;

static struct spinlock fs_lock;
static bool fs_lock_ready;

/* A location of one 32-byte directory entry inside a directory's chain. */
struct dir_slot {
    uint32_t cluster;
    uint32_t offset; /* byte offset inside the cluster */
};

/* Everything a lookup learned about one directory entry. */
struct entry_info {
    struct dir_slot short_slot; /* the 8.3 entry                     */
    struct dir_slot first_slot; /* first LFN entry, or short_slot     */
    uint32_t lfn_count;         /* long-name entries before the short */
    uint8_t attributes;
    uint32_t first_cluster;
    uint32_t size;
    uint8_t short_name[FAT32_NAME_LENGTH];
    char name[VFS_NAME_MAX]; /* long name when valid, else short */
};

static void fs_lock_acquire(uint64_t *flags) {
    if (fs_lock_ready) {
        *flags = spin_lock_irqsave(&fs_lock);
    } else {
        *flags = 0;
    }
}

static void fs_lock_release(uint64_t flags) {
    if (fs_lock_ready) {
        spin_unlock_irqrestore(&fs_lock, flags);
    }
}

static uint16_t read_u16(const uint8_t *data, uint32_t offset) {
    return (uint16_t)(data[offset] | ((uint16_t)data[offset + 1] << 8));
}

static uint32_t read_u32(const uint8_t *data, uint32_t offset) {
    return (uint32_t)data[offset] | ((uint32_t)data[offset + 1] << 8) |
           ((uint32_t)data[offset + 2] << 16) |
           ((uint32_t)data[offset + 3] << 24);
}

static void write_u16(uint8_t *data, uint32_t offset, uint16_t value) {
    data[offset] = (uint8_t)(value & 0xFF);
    data[offset + 1] = (uint8_t)(value >> 8);
}

static void write_u32(uint8_t *data, uint32_t offset, uint32_t value) {
    data[offset] = (uint8_t)(value & 0xFF);
    data[offset + 1] = (uint8_t)((value >> 8) & 0xFF);
    data[offset + 2] = (uint8_t)((value >> 16) & 0xFF);
    data[offset + 3] = (uint8_t)((value >> 24) & 0xFF);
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

static size_t text_length(const char *text) {
    size_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    return length;
}

static void copy_string(char *destination, const char *source, size_t max) {
    size_t i = 0;
    while (source[i] != '\0' && i + 1 < max) {
        destination[i] = source[i];
        i++;
    }
    destination[i] = '\0';
}

/* ------------------------------------------------------------------------- */
/* Sectors and clusters                                                      */
/* ------------------------------------------------------------------------- */

static bool read_sector(struct fat32_volume *volume, uint32_t sector,
                        void *buffer) {
    return block_read(volume->device, sector, 1, buffer);
}

static bool write_sector(struct fat32_volume *volume, uint32_t sector,
                         const void *buffer) {
    return block_write(volume->device, sector, 1, buffer);
}

static bool cluster_valid(const struct fat32_volume *volume, uint32_t cluster) {
    return cluster >= 2 && cluster < volume->cluster_count + 2;
}

static bool read_cluster(struct fat32_volume *volume, uint32_t cluster) {
    if (!cluster_valid(volume, cluster)) {
        return false;
    }
    uint64_t lba = volume->data_start +
                   (uint64_t)(cluster - 2) * volume->sectors_per_cluster;
    return block_read(volume->device, lba, volume->sectors_per_cluster,
                      cluster_buffer);
}

static bool write_cluster(struct fat32_volume *volume, uint32_t cluster) {
    if (!cluster_valid(volume, cluster)) {
        return false;
    }
    uint64_t lba = volume->data_start +
                   (uint64_t)(cluster - 2) * volume->sectors_per_cluster;
    return block_write(volume->device, lba, volume->sectors_per_cluster,
                       cluster_buffer);
}

/* Write zeros over a whole cluster without disturbing cluster_buffer: the
 * caller may still be holding a directory cluster in it. */
static bool zero_cluster(struct fat32_volume *volume, uint32_t cluster) {
    if (!cluster_valid(volume, cluster)) {
        return false;
    }
    uint64_t lba = volume->data_start +
                   (uint64_t)(cluster - 2) * volume->sectors_per_cluster;
    for (uint32_t i = 0; i < 512; i++) {
        sector_buffer[i] = 0;
    }
    for (uint32_t sector = 0; sector < volume->sectors_per_cluster; sector++) {
        if (!write_sector(volume, (uint32_t)(lba + sector), sector_buffer)) {
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* FAT                                                                       */
/* ------------------------------------------------------------------------- */

static bool fat_read_entry(struct fat32_volume *volume, uint32_t cluster,
                           uint32_t *value) {
    if (cluster >= volume->cluster_count + 2) {
        return false;
    }
    uint32_t offset = cluster * 4;
    uint32_t sector = volume->reserved_sectors + offset / 512;
    uint32_t index = (offset % 512) / 4;

    if (!read_sector(volume, sector, sector_buffer)) {
        return false;
    }
    *value = read_u32(sector_buffer, index * 4) & FAT32_MASK;
    return true;
}

/*
 * Store one entry in every FAT copy. The top four bits of a FAT32 entry are
 * reserved and carry the media descriptor in entry 0, so they are preserved
 * rather than overwritten.
 */
static bool fat_write_entry(struct fat32_volume *volume, uint32_t cluster,
                            uint32_t value) {
    if (cluster >= volume->cluster_count + 2) {
        return false;
    }
    uint32_t offset = cluster * 4;
    for (uint32_t copy = 0; copy < volume->fat_count; copy++) {
        uint32_t sector = volume->reserved_sectors + copy * volume->fat_sectors +
                          offset / 512;
        uint32_t index = (offset % 512) / 4;
        if (!read_sector(volume, sector, sector_buffer)) {
            return false;
        }
        uint32_t raw = read_u32(sector_buffer, index * 4);
        raw = (raw & 0xF0000000u) | (value & FAT32_MASK);
        write_u32(sector_buffer, index * 4, raw);
        if (!write_sector(volume, sector, sector_buffer)) {
            return false;
        }
    }
    return true;
}

static void fsinfo_store(struct fat32_volume *volume) {
    if (volume->fsinfo_sector == 0) {
        return;
    }
    if (!read_sector(volume, volume->fsinfo_sector, sector_buffer)) {
        return;
    }
    if (read_u32(sector_buffer, 0) != FAT32_FSINFO_LEAD ||
        read_u32(sector_buffer, 484) != FAT32_FSINFO_MID) {
        return;
    }
    write_u32(sector_buffer, 488, volume->free_clusters);
    write_u32(sector_buffer, 492, volume->next_free_hint);
    (void)write_sector(volume, volume->fsinfo_sector, sector_buffer);
}

static bool cluster_is_free(struct fat32_volume *volume, uint32_t cluster,
                            bool *free) {
    uint32_t value;
    if (!fat_read_entry(volume, cluster, &value)) {
        return false;
    }
    *free = (value == 0);
    return true;
}

/*
 * Hand out one cluster: mark it end-of-chain, zero it, and move the hint past
 * it. The search starts at the hint, wraps once, and is bounded by the cluster
 * count, so a corrupt hint cannot make it scan forever. A failure to read the
 * FAT is reported as ENOSPC-free failure rather than as a free cluster.
 */
static int fat_alloc_cluster(struct fat32_volume *volume, uint32_t *out) {
    uint32_t total = volume->cluster_count;
    uint32_t start = volume->next_free_hint;
    if (start < 2 || start >= total + 2) {
        start = 2;
    }

    for (uint32_t pass = 0; pass < 2; pass++) {
        uint32_t begin = (pass == 0) ? start : 2;
        uint32_t end = (pass == 0) ? total + 2 : start;

        for (uint32_t cluster = begin; cluster < end; cluster++) {
            bool free = false;
            if (!cluster_is_free(volume, cluster, &free)) {
                return -ECHOS_EIO;
            }
            if (!free) {
                continue;
            }
            if (!fat_write_entry(volume, cluster, FAT32_EOC_MARK)) {
                return -ECHOS_EIO;
            }
            if (!zero_cluster(volume, cluster)) {
                (void)fat_write_entry(volume, cluster, 0);
                return -ECHOS_EIO;
            }
            volume->next_free_hint = cluster + 1 < total + 2 ? cluster + 1 : 2;
            if (volume->free_clusters != FAT32_FREE_UNKNOWN &&
                volume->free_clusters > 0) {
                volume->free_clusters--;
            }
            volume->allocated_runs++;
            fsinfo_store(volume);
            *out = cluster;
            return 0;
        }
    }
    return -ECHOS_ENOSPC;
}

/* Next cluster in a chain; *out == 0 means end of chain. */
static bool chain_next(struct fat32_volume *volume, uint32_t cluster,
                       uint32_t *out) {
    uint32_t value;
    if (!fat_read_entry(volume, cluster, &value)) {
        return false;
    }
    if (value >= FAT32_EOC) {
        *out = 0;
        return true;
    }
    if (value < 2 || value == FAT32_BAD || value >= volume->cluster_count + 2) {
        return false; /* a hole, a bad cluster or an out-of-range link */
    }
    *out = value;
    return true;
}

/* The `index`-th cluster of a chain (0-based). */
static bool chain_nth(struct fat32_volume *volume, uint32_t first,
                      uint64_t index, uint32_t *out) {
    uint32_t cluster = first;
    uint32_t guard = 0;

    if (!cluster_valid(volume, first)) {
        return false;
    }
    while (index > 0) {
        uint32_t next;
        if (!chain_next(volume, cluster, &next) || next == 0) {
            return false;
        }
        cluster = next;
        if (++guard > volume->cluster_count) {
            return false; /* cycle */
        }
        index--;
    }
    *out = cluster;
    return true;
}

/* Count the clusters reachable from `first`; fails on a broken or cyclic chain. */
static bool chain_count(struct fat32_volume *volume, uint32_t first,
                        uint32_t *count, uint32_t *last) {
    uint32_t cluster = first;
    uint32_t seen = 0;

    if (first < 2) {
        *count = 0;
        *last = 0;
        return true;
    }
    if (!cluster_valid(volume, first)) {
        return false;
    }
    for (;;) {
        uint32_t next;
        seen++;
        if (seen > volume->cluster_count) {
            return false; /* cycle */
        }
        if (!chain_next(volume, cluster, &next)) {
            return false;
        }
        if (next == 0) {
            *count = seen;
            *last = cluster;
            return true;
        }
        cluster = next;
    }
}

/*
 * Release a whole chain. The chain is validated first, so a malformed or
 * cyclic one is left untouched instead of being half-freed.
 */
static int free_chain(struct fat32_volume *volume, uint32_t first) {
    uint32_t count = 0;
    uint32_t last = 0;
    if (first < 2) {
        return 0;
    }
    if (!chain_count(volume, first, &count, &last)) {
        return -ECHOS_EIO;
    }

    uint32_t cluster = first;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t next = 0;
        if (!chain_next(volume, cluster, &next)) {
            return -ECHOS_EIO;
        }
        if (!fat_write_entry(volume, cluster, 0)) {
            return -ECHOS_EIO;
        }
        cluster = next;
    }
    if (volume->free_clusters != FAT32_FREE_UNKNOWN) {
        volume->free_clusters += count;
    }
    fsinfo_store(volume);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Mount                                                                     */
/* ------------------------------------------------------------------------- */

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
    uint32_t fsinfo_sector = read_u16(boot, 48);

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

    /*
     * Geometry must be self-consistent *and* fit the actual device. A boot
     * sector that merely carries 0x55AA is not trusted beyond these checks:
     * every region the driver will touch (FAT, data area, root cluster) is
     * bounded against the values read from the BPB and the device capacity.
     */
    if (total_sectors > device->sector_count) {
        return false; /* the BPB claims more sectors than the disk holds */
    }
    if ((uint64_t)reserved + fat_area > device->sector_count) {
        return false; /* the FAT area runs past the device */
    }

    uint64_t data_sectors = total_sectors - reserved - fat_area;
    uint64_t cluster_count = data_sectors / sectors_per_cluster;
    if (cluster_count == 0 || cluster_count > 0x0FFFFFF5u) {
        return false;
    }

    /* A cluster index must land inside the FAT region, or fat_read_entry()
     * would read outside the FAT and into the data area. */
    uint64_t fat_entries = ((uint64_t)fat_size32 * bytes_per_sector) / 4;
    if (fat_entries < cluster_count + 2) {
        return false;
    }

    /* The root is a cluster, and it must be a real data cluster. */
    if (root_cluster < 2 || (uint64_t)root_cluster >= cluster_count + 2) {
        return false;
    }

    /* The driver's static cluster buffer is FAT32_MAX_CLUSTER_BYTES. */
    if ((uint64_t)sectors_per_cluster * bytes_per_sector >
        FAT32_MAX_CLUSTER_BYTES) {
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

    volume->writable = block_writable(device);
    volume->fsinfo_sector = 0;
    volume->next_free_hint = 2;
    volume->free_clusters = FAT32_FREE_UNKNOWN;
    volume->allocated_runs = 0;

    /*
     * FSInfo is advisory, so it is validated and then either believed or
     * ignored. A free count larger than the volume, or a hint outside the data
     * area, is exactly the kind of stale value a badly shut-down system leaves
     * behind; neither is allowed to steer allocation.
     */
    if (fsinfo_sector >= reserved && fsinfo_sector < volume->data_start) {
        if (read_sector(volume, fsinfo_sector, sector_buffer) &&
            read_u32(sector_buffer, 0) == FAT32_FSINFO_LEAD &&
            read_u32(sector_buffer, 484) == FAT32_FSINFO_MID) {
            uint32_t free_count = read_u32(sector_buffer, 488);
            uint32_t hint = read_u32(sector_buffer, 492);
            if (free_count != FAT32_FREE_UNKNOWN &&
                free_count <= volume->cluster_count) {
                volume->free_clusters = free_count;
            }
            if (hint >= 2 && hint < volume->cluster_count + 2) {
                volume->next_free_hint = hint;
            }
            volume->fsinfo_sector = fsinfo_sector;
        }
    }

    if (!fs_lock_ready) {
        spin_init(&fs_lock);
        fs_lock_ready = true;
    }
    return true;
}

uint32_t fat32_free_clusters(const struct fat32_volume *volume) {
    return volume->free_clusters;
}

bool fat32_sync(struct fat32_volume *volume) {
    if (volume == NULL || !volume->writable) {
        return true;
    }
    if (volume->device->flush == NULL) {
        return true; /* no cache to flush; nothing to lie about */
    }
    return block_flush(volume->device);
}

/* ------------------------------------------------------------------------- */
/* Names                                                                     */
/* ------------------------------------------------------------------------- */

static bool short_char_ok(char c) {
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
        return true;
    }
    switch (c) {
        case '$': case '%': case '\'': case '-': case '_': case '@': case '~':
        case '`': case '!': case '(': case ')': case '{': case '}': case '^':
        case '#': case '&':
            return true;
        default:
            return false;
    }
}

/* Reject what cannot be stored, before anything is modified. */
static int validate_name(const char *name) {
    size_t length = text_length(name);
    if (length == 0) {
        return -ECHOS_EINVAL;
    }
    if (length >= VFS_NAME_MAX) {
        return -ECHOS_ENAMETOOLONG;
    }
    if (name[0] == '.') {
        return -ECHOS_EINVAL; /* "." ".." and dotfiles are not supported */
    }
    if (name[0] == ' ' || name[length - 1] == ' ' || name[length - 1] == '.') {
        return -ECHOS_EINVAL;
    }
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c > 0x7E) {
            return -ECHOS_EINVAL; /* ASCII only: the VFS is byte-oriented */
        }
        switch (c) {
            case '"': case '*': case '/': case ':': case '<': case '>':
            case '?': case '\\': case '|':
                return -ECHOS_EINVAL;
            default:
                break;
        }
    }
    return 0;
}

/*
 * Split `name` at its last dot into base and extension. A leading dot is not a
 * separator (and is already rejected), and a trailing dot is rejected.
 */
static void split_name(const char *name, char *base, size_t base_size,
                       char *extension, size_t extension_size) {
    size_t length = text_length(name);
    size_t dot = length;
    for (size_t i = 1; i < length; i++) {
        if (name[i] == '.') {
            dot = i;
        }
    }

    size_t base_length = (dot < length) ? dot : length;
    size_t written = 0;
    for (size_t i = 0; i < base_length && written + 1 < base_size; i++) {
        base[written++] = name[i];
    }
    base[written] = '\0';

    size_t extension_length = (dot < length) ? length - dot - 1 : 0;
    written = 0;
    for (size_t i = 0; i < extension_length && written + 1 < extension_size;
         i++) {
        extension[written++] = name[dot + 1 + i];
    }
    extension[written] = '\0';
}

/* Case-sensitive comparison: only a name that already reads as its 8.3 form
 * skips the long-name entries, so "hello.txt" keeps its lowercase spelling
 * instead of being silently shouted back at the user. */
static bool text_equal(const char *left, const char *right) {
    while (*left != '\0' && *right != '\0') {
        if (*left != *right) {
            return false;
        }
        left++;
        right++;
    }
    return *left == '\0' && *right == '\0';
}

/* True when the name is already a legal, uppercase 8.3 name. */
static bool is_plain_83(const char *base, const char *extension) {
    size_t base_length = text_length(base);
    size_t extension_length = text_length(extension);
    if (base_length == 0 || base_length > 8 || extension_length > 3) {
        return false;
    }
    for (size_t i = 0; i < base_length; i++) {
        if (!short_char_ok(base[i])) {
            return false;
        }
    }
    for (size_t i = 0; i < extension_length; i++) {
        if (!short_char_ok(extension[i])) {
            return false;
        }
    }
    return true;
}

static void build_short_bytes(const char *base, const char *extension,
                              uint8_t out[FAT32_NAME_LENGTH]) {
    for (uint32_t i = 0; i < FAT32_NAME_LENGTH; i++) {
        out[i] = ' ';
    }
    size_t base_length = text_length(base);
    for (size_t i = 0; i < base_length && i < 8; i++) {
        out[i] = (uint8_t)upper(base[i]);
    }
    size_t extension_length = text_length(extension);
    for (size_t i = 0; i < extension_length && i < 3; i++) {
        out[8 + i] = (uint8_t)upper(extension[i]);
    }
}

/* Does a raw 8.3 name already exist in `dir_cluster`? */
static bool short_name_taken(struct fat32_volume *volume, uint32_t dir_cluster,
                             const uint8_t short_name[FAT32_NAME_LENGTH]) {
    uint32_t cluster = dir_cluster;
    uint32_t guard = 0;

    while (cluster_valid(volume, cluster) &&
           guard++ < volume->cluster_count) {
        if (!read_cluster(volume, cluster)) {
            return true; /* cannot prove it is free: treat it as taken */
        }
        uint32_t entries = volume->cluster_bytes / FAT32_DIR_ENTRY;
        for (uint32_t i = 0; i < entries; i++) {
            const uint8_t *raw = cluster_buffer + i * FAT32_DIR_ENTRY;
            if (raw[0] == 0x00) {
                return false;
            }
            if (raw[0] == 0xE5) {
                continue;
            }
            if ((raw[11] & FAT32_ATTR_VOLUME) != 0 &&
                raw[11] != FAT32_LFN_ATTR) {
                continue;
            }
            if (raw[11] == FAT32_LFN_ATTR) {
                continue;
            }
            bool same = true;
            for (uint32_t c = 0; c < FAT32_NAME_LENGTH; c++) {
                if (raw[c] != short_name[c]) {
                    same = false;
                    break;
                }
            }
            if (same) {
                return true;
            }
        }
        uint32_t next;
        if (!chain_next(volume, cluster, &next)) {
            return true;
        }
        cluster = next;
    }
    return true;
}

/*
 * Build a unique 8.3 alias. A name that is already plain 8.3 keeps itself; any
 * other name is squeezed into 6 characters plus "~N" so there is always room
 * for a discriminator, and N is bumped until the directory does not have it.
 */
static int build_short_name(struct fat32_volume *volume, uint32_t dir_cluster,
                            const char *name,
                            uint8_t short_name[FAT32_NAME_LENGTH],
                            bool *needs_lfn) {
    char base[VFS_NAME_MAX];
    char extension[VFS_NAME_MAX];
    split_name(name, base, sizeof(base), extension, sizeof(extension));

    build_short_bytes(base, extension, short_name);
    bool plain = is_plain_83(base, extension);

    /* Does the requested name already read exactly as its short form? */
    char rendered[13];
    size_t written = 0;
    for (uint32_t i = 0; i < 8 && short_name[i] != ' '; i++) {
        rendered[written++] = (char)short_name[i];
    }
    if (short_name[8] != ' ') {
        rendered[written++] = '.';
        for (uint32_t i = 8; i < 11 && short_name[i] != ' '; i++) {
            rendered[written++] = (char)short_name[i];
        }
    }
    rendered[written] = '\0';

    bool exact = plain && text_equal(rendered, name);
    if (exact && !short_name_taken(volume, dir_cluster, short_name)) {
        *needs_lfn = false;
        return 0;
    }

    /* Build the squeezed stem, then number it until it is free. */
    char stem[7];
    size_t base_length = text_length(base);
    size_t kept = 0;
    for (size_t i = 0; i < base_length && kept < 6; i++) {
        char c = upper(base[i]);
        if (c == ' ' || c == '.') {
            continue;
        }
        stem[kept++] = short_char_ok(c) ? c : '_';
    }
    if (kept == 0) {
        stem[kept++] = 'F';
    }
    stem[kept] = '\0';

    char tail[4];
    size_t extension_length = text_length(extension);
    size_t tail_length = 0;
    for (size_t i = 0; i < extension_length && tail_length < 3; i++) {
        char c = upper(extension[i]);
        if (c == ' ' || c == '.') {
            continue;
        }
        tail[tail_length++] = short_char_ok(c) ? c : '_';
    }
    tail[tail_length] = '\0';

    for (uint32_t number = 1; number < 1000000; number++) {
        char candidate_base[9];
        char digits[8];
        uint32_t digit_count = 0;
        uint32_t value = number;
        do {
            digits[digit_count++] = (char)('0' + value % 10);
            value /= 10;
        } while (value != 0 && digit_count < sizeof(digits));

        size_t at = 0;
        for (size_t i = 0; i < kept && at < 8; i++) {
            candidate_base[at++] = stem[i];
        }
        candidate_base[at++] = '~';
        for (uint32_t i = 0; i < digit_count && at < 8; i++) {
            candidate_base[at++] = digits[digit_count - 1 - i];
        }
        candidate_base[at] = '\0';

        build_short_bytes(candidate_base, tail, short_name);
        if (!short_name_taken(volume, dir_cluster, short_name)) {
            *needs_lfn = true;
            return 0;
        }
    }
    return -ECHOS_EEXIST; /* every alias is taken: refuse rather than corrupt */
}

/* ------------------------------------------------------------------------- */
/* Long names                                                                */
/* ------------------------------------------------------------------------- */

static uint8_t short_name_checksum_bytes(const uint8_t *name) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < FAT32_NAME_LENGTH; i++) {
        sum = (uint8_t)(((sum & 1) != 0 ? 0x80 : 0) + (sum >> 1) + name[i]);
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

/* True once every part has arrived: the chain is built from the back, and
 * lfn_next_sequence counts down to 0 after the part numbered 1 is stored. */
static bool lfn_complete(void) {
    return lfn_active && lfn_next_sequence == 0;
}

/* Encode 13 characters of `name` into one 32-byte long-name entry. */
static void lfn_build(uint8_t *raw, uint8_t sequence, bool last,
                      const char *name, uint8_t checksum) {
    static const uint32_t positions[13] = {1,  3,  5,  7,  9,  14, 16,
                                           18, 20, 22, 24, 28, 30};
    size_t length = text_length(name);
    uint32_t base = (uint32_t)(sequence - 1) * 13;

    for (uint32_t i = 0; i < FAT32_DIR_ENTRY; i++) {
        raw[i] = 0;
    }
    raw[0] = (uint8_t)(sequence | (last ? FAT32_LFN_LAST : 0));
    raw[11] = FAT32_LFN_ATTR;
    raw[12] = 0;
    raw[13] = checksum;
    raw[26] = 0;
    raw[27] = 0;

    for (uint32_t slot = 0; slot < 13; slot++) {
        uint32_t index = base + slot;
        uint16_t unit;
        if (index < length) {
            unit = (uint16_t)(unsigned char)name[index];
        } else if (index == length) {
            unit = 0x0000;
        } else {
            unit = 0xFFFF;
        }
        write_u16(raw, positions[slot], unit);
    }
}

/* ------------------------------------------------------------------------- */
/* Directory entries                                                         */
/* ------------------------------------------------------------------------- */

static bool dir_advance(struct fat32_volume *volume, struct dir_slot *slot) {
    slot->offset += FAT32_DIR_ENTRY;
    if (slot->offset < volume->cluster_bytes) {
        return true;
    }
    uint32_t next;
    if (!chain_next(volume, slot->cluster, &next) || next == 0) {
        return false;
    }
    slot->cluster = next;
    slot->offset = 0;
    return true;
}

/* Copy one 32-byte entry into the directory cluster and write it back. */
static int dir_store_entry(struct fat32_volume *volume, struct dir_slot slot,
                           const uint8_t *raw) {
    if (slot.offset + FAT32_DIR_ENTRY > volume->cluster_bytes) {
        return -ECHOS_EIO;
    }
    if (!read_cluster(volume, slot.cluster)) {
        return -ECHOS_EIO;
    }
    for (uint32_t i = 0; i < FAT32_DIR_ENTRY; i++) {
        cluster_buffer[slot.offset + i] = raw[i];
    }
    if (!write_cluster(volume, slot.cluster)) {
        return -ECHOS_EIO;
    }
    return 0;
}

static uint32_t entry_first_cluster(const uint8_t *raw) {
    return (uint32_t)read_u16(raw, 26) | ((uint32_t)read_u16(raw, 20) << 16);
}

static void entry_set_first_cluster(uint8_t *raw, uint32_t cluster) {
    write_u16(raw, 26, (uint16_t)(cluster & 0xFFFF));
    write_u16(raw, 20, (uint16_t)(cluster >> 16));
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

/*
 * Find one entry by name. `found` distinguishes "no such name" from an I/O
 * failure, which the earlier read-only driver could not. The returned slot
 * points at the short entry, and the LFN chain's first slot and length are
 * reported so deletion can remove the whole chain.
 */
static bool dir_find(struct fat32_volume *volume, uint32_t dir_cluster,
                     const char *name, struct entry_info *info, bool *found) {
    uint32_t cluster = dir_cluster;
    uint32_t guard = 0;
    uint32_t lfn_entries = 0;
    struct dir_slot lfn_start = {0, 0};

    *found = false;
    lfn_reset();

    while (cluster_valid(volume, cluster) &&
           guard++ < volume->cluster_count) {
        if (!read_cluster(volume, cluster)) {
            return false;
        }

        uint32_t entries = volume->cluster_bytes / FAT32_DIR_ENTRY;
        for (uint32_t i = 0; i < entries; i++) {
            uint32_t offset = i * FAT32_DIR_ENTRY;
            const uint8_t *raw = cluster_buffer + offset;

            if (raw[0] == 0x00) {
                return true; /* end of directory: not found */
            }
            if (raw[0] == 0xE5) {
                lfn_reset();
                lfn_entries = 0;
                continue;
            }
            if (raw[11] == FAT32_LFN_ATTR) {
                uint8_t order = raw[0];
                uint8_t sequence = (uint8_t)(order & 0x1F);
                if ((order & FAT32_LFN_LAST) != 0) {
                    if (sequence == 0 ||
                        (uint32_t)sequence * 13 > FAT32_LFN_CHARS) {
                        lfn_reset();
                        lfn_entries = 0;
                        continue;
                    }
                    lfn_reset();
                    lfn_active = true;
                    lfn_checksum = raw[13];
                    lfn_store(sequence, (const struct fat32_raw_dir_entry *)raw);
                    lfn_next_sequence = (uint8_t)(sequence - 1);
                    lfn_entries = 1;
                    lfn_start.cluster = cluster;
                    lfn_start.offset = offset;
                } else if (lfn_active && sequence != 0 &&
                           sequence == lfn_next_sequence) {
                    lfn_store(sequence, (const struct fat32_raw_dir_entry *)raw);
                    lfn_next_sequence = (uint8_t)(sequence - 1);
                    lfn_entries++;
                } else {
                    lfn_reset();
                    lfn_entries = 0;
                }
                continue;
            }
            if ((raw[11] & FAT32_ATTR_VOLUME) != 0) {
                lfn_reset();
                lfn_entries = 0;
                continue; /* volume label */
            }

            char candidate[13];
            entry_name((const struct fat32_raw_dir_entry *)raw, candidate);
            bool long_ok = lfn_complete() &&
                           short_name_checksum_bytes(raw) == lfn_checksum &&
                           lfn_name[0] != '\0';
            bool matched = false;
            if (candidate[0] != '.') {
                if (long_ok && name_equal(lfn_name, name)) {
                    matched = true;
                } else if (name_equal(candidate, name)) {
                    matched = true;
                }
            }
            if (!matched) {
                lfn_reset();
                lfn_entries = 0;
                continue;
            }

            info->short_slot.cluster = cluster;
            info->short_slot.offset = offset;
            info->first_slot = (long_ok && lfn_entries != 0) ? lfn_start
                                                            : info->short_slot;
            info->lfn_count = (long_ok && lfn_entries != 0) ? lfn_entries : 0;
            info->attributes = raw[11];
            info->first_cluster = entry_first_cluster(raw);
            info->size = read_u32(raw, 28);
            for (uint32_t c = 0; c < FAT32_NAME_LENGTH; c++) {
                info->short_name[c] = raw[c];
            }
            copy_string(info->name, long_ok ? lfn_name : candidate,
                        sizeof(info->name));
            *found = true;
            return true;
        }

        uint32_t next;
        if (!chain_next(volume, cluster, &next)) {
            return false;
        }
        cluster = next;
    }
    return true;
}

/* Mark `slots` entries starting at `first` as deleted (0xE5). */
static int dir_mark_deleted(struct fat32_volume *volume, struct dir_slot first,
                            uint32_t slots) {
    struct dir_slot slot = first;
    for (uint32_t i = 0; i < slots; i++) {
        if (!read_cluster(volume, slot.cluster)) {
            return -ECHOS_EIO;
        }
        cluster_buffer[slot.offset] = 0xE5;
        if (!write_cluster(volume, slot.cluster)) {
            return -ECHOS_EIO;
        }
        if (i + 1 < slots && !dir_advance(volume, &slot)) {
            return -ECHOS_EIO;
        }
    }
    return 0;
}

/*
 * Find a run of `need` free entry slots. A run never spans a cluster: if the
 * free space at the end of a cluster is too short, the next cluster is tried,
 * and a directory whose last cluster has no room is extended by the caller.
 * `at_end` is set when the scan reached the end-of-directory marker, which
 * means appending after it is correct as well.
 */
static bool dir_find_run(struct fat32_volume *volume, uint32_t dir_cluster,
                         uint32_t need, struct dir_slot *out, bool *at_end) {
    uint32_t cluster = dir_cluster;
    uint32_t guard = 0;

    *at_end = false;
    while (cluster_valid(volume, cluster) &&
           guard++ < volume->cluster_count) {
        if (!read_cluster(volume, cluster)) {
            return false;
        }
        uint32_t entries = volume->cluster_bytes / FAT32_DIR_ENTRY;
        uint32_t run_start = 0;
        uint32_t run_length = 0;
        bool reached_end = false;

        for (uint32_t i = 0; i < entries; i++) {
            uint8_t first = cluster_buffer[i * FAT32_DIR_ENTRY];
            if (first == 0x00) {
                /* The end marker means every slot from here on is unused. */
                if (run_length == 0) {
                    run_start = i;
                }
                run_length += entries - i;
                reached_end = true;
                break;
            }
            if (first == 0xE5) {
                if (run_length == 0) {
                    run_start = i;
                }
                run_length++;
            } else {
                run_length = 0;
            }
            if (run_length == need) {
                out->cluster = cluster;
                out->offset = run_start * FAT32_DIR_ENTRY;
                return true;
            }
        }

        if (run_length >= need) {
            out->cluster = cluster;
            out->offset = run_start * FAT32_DIR_ENTRY;
            return true;
        }
        if (reached_end) {
            *at_end = true;
            return false;
        }

        uint32_t next;
        if (!chain_next(volume, cluster, &next)) {
            return false;
        }
        cluster = next;
    }
    *at_end = true; /* the chain ended: append to it */
    return false;
}

/* Add one cluster to the end of a directory chain. */
static int dir_extend(struct fat32_volume *volume, uint32_t dir_cluster,
                      uint32_t *new_cluster) {
    uint32_t count = 0;
    uint32_t last = 0;
    if (!chain_count(volume, dir_cluster, &count, &last)) {
        return -ECHOS_EIO;
    }
    uint32_t fresh;
    int status = fat_alloc_cluster(volume, &fresh);
    if (status < 0) {
        return status;
    }
    if (!fat_write_entry(volume, last, fresh)) {
        (void)free_chain(volume, fresh);
        return -ECHOS_EIO;
    }
    *new_cluster = fresh;
    return 0;
}

/*
 * Create a directory entry: a validated LFN chain when the name does not fit
 * 8.3 exactly, then the 8.3 entry itself. The alias is unique by construction
 * and the checksum ties the two together, so a reader either sees the long
 * name or the alias, never a mismatch.
 */
static int dir_add(struct fat32_volume *volume, uint32_t dir_cluster,
                   const char *name, uint8_t attributes,
                   uint32_t first_cluster, uint32_t size,
                   struct dir_slot *short_slot, char *stored_name) {
    int status = validate_name(name);
    if (status < 0) {
        return status;
    }
    if (text_length(name) >= VFS_NAME_MAX) {
        return -ECHOS_ENAMETOOLONG;
    }

    struct entry_info existing;
    bool found = false;
    if (!dir_find(volume, dir_cluster, name, &existing, &found)) {
        return -ECHOS_EIO;
    }
    if (found) {
        return -ECHOS_EEXIST;
    }

    uint8_t short_name[FAT32_NAME_LENGTH];
    bool needs_lfn = false;
    status = build_short_name(volume, dir_cluster, name, short_name, &needs_lfn);
    if (status < 0) {
        return status;
    }

    size_t name_length = text_length(name);
    uint32_t lfn_entries = needs_lfn ? (uint32_t)(name_length / 13 + 1) : 0;
    uint32_t need = lfn_entries + 1;
    uint32_t per_cluster = volume->cluster_bytes / FAT32_DIR_ENTRY;
    if (per_cluster == 0 || need > per_cluster) {
        return -ECHOS_ENAMETOOLONG;
    }

    struct dir_slot run = {0, 0};
    bool at_end = false;
    bool placed = false;
    for (uint32_t attempt = 0; attempt < 8; attempt++) {
        if (dir_find_run(volume, dir_cluster, need, &run, &at_end)) {
            placed = true;
            break;
        }
        uint32_t extended = 0;
        status = dir_extend(volume, dir_cluster, &extended);
        if (status < 0) {
            return status;
        }
    }
    if (!placed) {
        return -ECHOS_ENOSPC;
    }

    uint8_t checksum = short_name_checksum_bytes(short_name);
    struct dir_slot slot = run;
    for (uint32_t sequence = lfn_entries; sequence >= 1; sequence--) {
        uint8_t raw[FAT32_DIR_ENTRY];
        lfn_build(raw, (uint8_t)sequence, sequence == lfn_entries, name,
                  checksum);
        status = dir_store_entry(volume, slot, raw);
        if (status < 0) {
            return status;
        }
        if (!dir_advance(volume, &slot)) {
            return -ECHOS_EIO;
        }
    }

    uint8_t raw[FAT32_DIR_ENTRY];
    for (uint32_t i = 0; i < FAT32_DIR_ENTRY; i++) {
        raw[i] = 0;
    }
    for (uint32_t i = 0; i < FAT32_NAME_LENGTH; i++) {
        raw[i] = short_name[i];
    }
    raw[11] = attributes;
    raw[12] = 0;
    entry_set_first_cluster(raw, first_cluster);
    write_u32(raw, 28, size);

    status = dir_store_entry(volume, slot, raw);
    if (status < 0) {
        return status;
    }

    *short_slot = slot;
    if (stored_name != NULL) {
        copy_string(stored_name, name, VFS_NAME_MAX);
    }
    return 0;
}

/* Rewrite size and first cluster of an existing entry. */
static int dir_update_meta(struct fat32_volume *volume, uint32_t dir_cluster,
                           const char *name, uint32_t first_cluster,
                           uint32_t size) {
    struct entry_info info;
    bool found = false;
    if (!dir_find(volume, dir_cluster, name, &info, &found)) {
        return -ECHOS_EIO;
    }
    if (!found) {
        return -ECHOS_ENOENT;
    }
    if (!read_cluster(volume, info.short_slot.cluster)) {
        return -ECHOS_EIO;
    }
    uint8_t *raw = cluster_buffer + info.short_slot.offset;
    entry_set_first_cluster(raw, first_cluster);
    write_u32(raw, 28, size);
    if (!write_cluster(volume, info.short_slot.cluster)) {
        return -ECHOS_EIO;
    }
    return 0;
}

/* True when a directory holds nothing but "." and "..". */
static bool dir_is_empty(struct fat32_volume *volume, uint32_t dir_cluster) {
    uint32_t cluster = dir_cluster;
    uint32_t guard = 0;

    while (cluster_valid(volume, cluster) &&
           guard++ < volume->cluster_count) {
        if (!read_cluster(volume, cluster)) {
            return false; /* cannot prove it is empty */
        }
        uint32_t entries = volume->cluster_bytes / FAT32_DIR_ENTRY;
        for (uint32_t i = 0; i < entries; i++) {
            const uint8_t *raw = cluster_buffer + i * FAT32_DIR_ENTRY;
            if (raw[0] == 0x00) {
                return true;
            }
            if (raw[0] == 0xE5) {
                continue;
            }
            if (raw[11] == FAT32_LFN_ATTR ||
                (raw[11] & FAT32_ATTR_VOLUME) != 0) {
                continue;
            }
            if (raw[0] == '.' && raw[1] == ' ') {
                continue; /* "." */
            }
            if (raw[0] == '.' && raw[1] == '.' && raw[2] == ' ') {
                continue; /* ".." */
            }
            return false;
        }
        uint32_t next;
        if (!chain_next(volume, cluster, &next)) {
            return false;
        }
        cluster = next;
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* File data                                                                 */
/* ------------------------------------------------------------------------- */

/*
 * Write `length` bytes at `offset` in a file's chain, or zeros when `source`
 * is NULL. Runs sector by sector with read-modify-write for partial sectors,
 * so no buffer proportional to the request is ever put on the stack and every
 * byte written is a byte the device accepted.
 */
static bool write_bytes(struct fat32_volume *volume, uint32_t first,
                        uint64_t offset, const uint8_t *source,
                        size_t length) {
    if (length == 0) {
        return true;
    }
    uint64_t index = offset / volume->cluster_bytes;
    uint32_t cluster;
    if (!chain_nth(volume, first, index, &cluster)) {
        return false;
    }
    uint64_t cluster_base = index * volume->cluster_bytes;

    size_t done = 0;
    while (done < length) {
        while (cluster_base + volume->cluster_bytes <= offset + done) {
            uint32_t next;
            if (!chain_next(volume, cluster, &next) || next == 0) {
                return false;
            }
            cluster = next;
            cluster_base += volume->cluster_bytes;
        }

        uint64_t position = offset + done;
        uint32_t within = (uint32_t)(position - cluster_base);
        uint32_t sector_index = within / volume->bytes_per_sector;
        if (sector_index >= volume->sectors_per_cluster) {
            return false;
        }
        uint32_t in_sector = within % volume->bytes_per_sector;
        size_t piece = volume->bytes_per_sector - in_sector;
        if (piece > length - done) {
            piece = length - done;
        }

        uint64_t lba = volume->data_start +
                       (uint64_t)(cluster - 2) * volume->sectors_per_cluster +
                       sector_index;
        if (in_sector == 0 && piece == volume->bytes_per_sector) {
            for (size_t i = 0; i < piece; i++) {
                sector_buffer[i] = source != NULL ? source[done + i] : 0;
            }
            if (!write_sector(volume, (uint32_t)lba, sector_buffer)) {
                return false;
            }
        } else {
            if (!read_sector(volume, (uint32_t)lba, sector_buffer)) {
                return false;
            }
            for (size_t i = 0; i < piece; i++) {
                sector_buffer[in_sector + i] =
                    source != NULL ? source[done + i] : 0;
            }
            if (!write_sector(volume, (uint32_t)lba, sector_buffer)) {
                return false;
            }
        }
        done += piece;
    }
    return true;
}

/*
 * Make a file's chain long enough for `end` bytes. New clusters are linked and
 * zeroed before anything can name them, and the bytes that become visible
 * between the old and new size are zeroed so a later read never sees stale
 * disk contents. `first` is updated when the file had no cluster at all.
 */
static int ensure_capacity(struct fat32_volume *volume, uint32_t *first,
                           uint64_t from_size, uint64_t end) {
    uint64_t needed = (end + volume->cluster_bytes - 1) / volume->cluster_bytes;
    if (needed == 0) {
        return 0;
    }

    if (*first < 2) {
        uint32_t fresh;
        int status = fat_alloc_cluster(volume, &fresh);
        if (status < 0) {
            return status;
        }
        *first = fresh;
    }

    uint32_t count = 0;
    uint32_t last = 0;
    if (!chain_count(volume, *first, &count, &last)) {
        return -ECHOS_EIO;
    }
    while ((uint64_t)count < needed) {
        uint32_t fresh;
        int status = fat_alloc_cluster(volume, &fresh);
        if (status < 0) {
            return status;
        }
        if (!fat_write_entry(volume, last, fresh)) {
            (void)free_chain(volume, fresh);
            return -ECHOS_EIO;
        }
        last = fresh;
        count++;
    }

    if (end > from_size) {
        if (!write_bytes(volume, *first, from_size, NULL,
                         (size_t)(end - from_size))) {
            return -ECHOS_EIO;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* VFS operations                                                            */
/* ------------------------------------------------------------------------- */

static bool fat32_root(void *fs, struct vfs_node *node) {
    struct fat32_volume *volume = fs;
    copy_string(node->name, "/", VFS_NAME_MAX);
    node->type = VFS_NODE_DIRECTORY;
    node->size = 0;
    node->cookie = volume->root_cluster;
    node->parent = 0;
    node->fs = volume;
    node->ops = fat32_vfs_ops();
    return true;
}

static bool fat32_lookup(void *fs, const struct vfs_node *parent,
                         const char *name, struct vfs_node *node) {
    struct fat32_volume *volume = fs;
    if (parent->type != VFS_NODE_DIRECTORY) {
        return false;
    }

    struct entry_info info;
    bool found = false;
    uint64_t flags;
    fs_lock_acquire(&flags);
    bool ok = dir_find(volume, (uint32_t)parent->cookie, name, &info, &found);
    fs_lock_release(flags);
    if (!ok || !found) {
        return false;
    }

    copy_string(node->name, info.name, VFS_NAME_MAX);
    node->type = (info.attributes & FAT32_ATTR_DIRECTORY) != 0
                     ? VFS_NODE_DIRECTORY
                     : VFS_NODE_FILE;
    node->size = node->type == VFS_NODE_FILE ? info.size : 0;
    node->cookie = info.first_cluster;
    node->parent = parent->cookie;
    node->fs = volume;
    node->ops = fat32_vfs_ops();
    return true;
}

static bool fat32_read(void *fs, const struct vfs_node *node, uint64_t offset,
                       void *buffer, size_t length, size_t *bytes_read) {
    struct fat32_volume *volume = fs;
    uint64_t flags;
    *bytes_read = 0;

    if (node->type != VFS_NODE_FILE || node->cookie < 2) {
        return false;
    }
    if (offset >= node->size) {
        return true;
    }
    if (length > node->size - offset) {
        length = (size_t)(node->size - offset);
    }

    fs_lock_acquire(&flags);
    uint64_t index = offset / volume->cluster_bytes;
    uint32_t cluster;
    if (!chain_nth(volume, (uint32_t)node->cookie, index, &cluster)) {
        fs_lock_release(flags);
        return false;
    }

    uint8_t *output = buffer;
    size_t done = 0;
    uint64_t cluster_base = index * volume->cluster_bytes;
    uint32_t within = (uint32_t)(offset - cluster_base);

    while (done < length) {
        if (!read_cluster(volume, cluster)) {
            fs_lock_release(flags);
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
            uint32_t next;
            if (!chain_next(volume, cluster, &next) || next == 0) {
                fs_lock_release(flags);
                return false;
            }
            cluster = next;
        }
    }

    fs_lock_release(flags);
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

    uint64_t flags;
    fs_lock_acquire(&flags);
    uint32_t cluster = (uint32_t)directory->cookie;
    uint32_t guard = 0;
    uint64_t seen = 0;
    lfn_reset();

    while (cluster_valid(volume, cluster) &&
           guard++ < volume->cluster_count) {
        if (!read_cluster(volume, cluster)) {
            fs_lock_release(flags);
            return false;
        }

        uint32_t entries = volume->cluster_bytes / FAT32_DIR_ENTRY;
        for (uint32_t i = 0; i < entries; i++) {
            const struct fat32_raw_dir_entry *raw =
                (const struct fat32_raw_dir_entry *)(cluster_buffer +
                                                     i * FAT32_DIR_ENTRY);

            if (raw->name[0] == 0x00) {
                fs_lock_release(flags);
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
            if ((raw->attributes & FAT32_ATTR_VOLUME) != 0) {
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
            if (lfn_complete() && short_name_checksum_bytes((const uint8_t *)raw)
                                      == lfn_checksum &&
                lfn_name[0] != '\0') {
                name = lfn_name;
            }

            if (seen == index) {
                copy_string(entry->name, name, VFS_NAME_MAX);
                entry->type = (raw->attributes & FAT32_ATTR_DIRECTORY) != 0
                                  ? VFS_NODE_DIRECTORY
                                  : VFS_NODE_FILE;
                entry->size = entry->type == VFS_NODE_FILE ? raw->size : 0;
                entry->cookie = raw->cluster_low |
                                ((uint64_t)raw->cluster_high << 16);
                fs_lock_release(flags);
                return true;
            }
            seen++;
            lfn_reset();
        }

        uint32_t next;
        if (!chain_next(volume, cluster, &next)) {
            fs_lock_release(flags);
            return false;
        }
        cluster = next;
    }
    fs_lock_release(flags);
    return false;
}

/*
 * The body of one write, with fs_lock already held. `offset` is absolute in
 * the file; this routine trusts the metadata it reads back from the directory
 * entry, never a descriptor's cached size.
 */
static int fat32_write_locked(struct fat32_volume *volume,
                              struct vfs_node *node, uint64_t offset,
                              const void *buffer, size_t length,
                              size_t *written) {
    uint64_t end = offset + length;
    if (end < offset || end > 0xFFFFFFFFull) {
        return -ECHOS_EFBIG; /* the directory entry stores a 32-bit size */
    }

    struct entry_info info;
    bool found = false;
    int status = 0;
    if (!dir_find(volume, (uint32_t)node->parent, node->name, &info, &found) ||
        !found) {
        return -ECHOS_ENOENT;
    }

    uint32_t first = info.first_cluster;
    uint64_t old_size = info.size;

    if (end > old_size) {
        status = ensure_capacity(volume, &first, old_size, end);
        if (status < 0) {
            return status;
        }
    }

    if (!write_bytes(volume, first, offset, buffer, length)) {
        return -ECHOS_EIO;
    }

    uint64_t new_size = end > old_size ? end : old_size;
    status = dir_update_meta(volume, (uint32_t)node->parent, node->name, first,
                             (uint32_t)new_size);
    if (status < 0) {
        return status;
    }
    if (!fat32_sync(volume)) {
        return -ECHOS_EIO; /* the device could not confirm the write */
    }

    node->size = new_size;
    node->cookie = first;
    *written = length;
    return 0;
}

static int fat32_write(void *fs, struct vfs_node *node, uint64_t offset,
                       const void *buffer, size_t length, size_t *written) {
    struct fat32_volume *volume = fs;
    *written = 0;
    if (!volume->writable) {
        return -ECHOS_EROFS;
    }
    if (node->type != VFS_NODE_FILE) {
        return -ECHOS_EISDIR;
    }
    if (length == 0) {
        return 0;
    }

    uint64_t flags;
    fs_lock_acquire(&flags);
    int status = fat32_write_locked(volume, node, offset, buffer, length,
                                    written);
    fs_lock_release(flags);
    return status;
}

/*
 * Atomic append. The position comes from the directory entry on disk, read
 * under fs_lock, and the same lock covers the write and the metadata update,
 * so two descriptors opened O_APPEND before either wrote cannot choose the
 * same offset: the second append observes the size the first just stored.
 */
static int fat32_append(void *fs, struct vfs_node *node, const void *buffer,
                        size_t length, size_t *written, uint64_t *position) {
    struct fat32_volume *volume = fs;
    *written = 0;
    *position = 0;
    if (!volume->writable) {
        return -ECHOS_EROFS;
    }
    if (node->type != VFS_NODE_FILE) {
        return -ECHOS_EISDIR;
    }
    if (length == 0) {
        return 0; /* nothing to place; the file is unchanged */
    }

    uint64_t flags;
    fs_lock_acquire(&flags);

    struct entry_info info;
    bool found = false;
    int status;
    if (!dir_find(volume, (uint32_t)node->parent, node->name, &info, &found) ||
        !found) {
        status = -ECHOS_ENOENT;
        goto done;
    }
    if ((info.attributes & FAT32_ATTR_DIRECTORY) != 0) {
        status = -ECHOS_EISDIR;
        goto done;
    }
    if (info.size > 0xFFFFFFFFull - length) {
        status = -ECHOS_EFBIG;
        goto done;
    }

    *position = info.size;
    status = fat32_write_locked(volume, node, info.size, buffer, length,
                                written);
done:
    fs_lock_release(flags);
    return status;
}

/*
 * Truncate with the directory entry published *before* any cluster is freed.
 *
 * FAT32 has no journal, so the only defensible ordering is "leak, never
 * dangle": if a later step fails, unreferenced clusters are lost but no
 * directory entry ever names a cluster the FAT has already released. The old
 * order (free the chain, then update the entry) could leave a live file
 * pointing at freed clusters and let another file reuse them.
 *
 *   1. publish the new size (and first cluster when shrinking to zero);
 *   2. detach the tail from the retained chain (EOC on the last kept node);
 *   3. free the detached tail;
 *   4. flush the device cache.
 */
static int fat32_truncate(void *fs, struct vfs_node *node, uint64_t size) {
    struct fat32_volume *volume = fs;
    if (!volume->writable) {
        return -ECHOS_EROFS;
    }
    if (size > 0xFFFFFFFFull) {
        return -ECHOS_EFBIG;
    }

    uint64_t flags;
    fs_lock_acquire(&flags);

    struct entry_info info;
    bool found = false;
    int status = 0;
    if (!dir_find(volume, (uint32_t)node->parent, node->name, &info, &found) ||
        !found) {
        status = -ECHOS_ENOENT;
        goto done;
    }

    uint32_t first = info.first_cluster;
    uint64_t old_size = info.size;
    uint32_t new_first = first;
    uint32_t detached = 0;    /* chain to free after the entry is published */
    uint32_t detach_last = 0; /* node whose link to `detached` is cut     */
    bool cut_link = false;

    if (size < old_size) {
        if (size == 0) {
            new_first = 0;
            detached = first;
        } else {
            uint64_t keep = (size + volume->cluster_bytes - 1) /
                            volume->cluster_bytes;
            uint32_t last;
            if (keep == 0 || !chain_nth(volume, first, keep - 1, &last)) {
                status = -ECHOS_EIO;
                goto done;
            }
            uint32_t tail = 0;
            if (!chain_next(volume, last, &tail)) {
                status = -ECHOS_EIO;
                goto done;
            }
            if (tail != 0) {
                cut_link = true;
                detach_last = last;
                detached = tail;
            }
        }
    } else if (size > old_size) {
        status = ensure_capacity(volume, &new_first, old_size, size);
        if (status < 0) {
            goto done;
        }
    }

    /* 1. Publish new metadata. Nothing has been freed yet, so a failure here
     *    leaves the file exactly as it was. */
    status = dir_update_meta(volume, (uint32_t)node->parent, node->name,
                             new_first, (uint32_t)size);
    if (status < 0) {
        goto done;
    }

    /* 2. Detach the tail. If this fails the entry already reports the smaller
     *    size, so the extra clusters are unreachable and merely leaked. */
    if (cut_link && !fat_write_entry(volume, detach_last, FAT32_EOC_MARK)) {
        status = -ECHOS_EIO;
        goto done;
    }

    /* 3. Release the detached chain exactly once. A failure here leaks
     *    clusters; the directory entry is already consistent. */
    if (detached >= 2) {
        int freed = free_chain(volume, detached);
        if (freed < 0) {
            status = freed;
            goto done;
        }
    }

    /* 4. Flush the device cache; a refusal is reported, never hidden. */
    if (!fat32_sync(volume)) {
        status = -ECHOS_EIO;
        goto done;
    }

    node->size = size;
    node->cookie = new_first;

done:
    fs_lock_release(flags);
    return status;
}

static void node_fill(struct fat32_volume *volume, struct vfs_node *node,
                      const struct vfs_node *parent, const char *name,
                      enum vfs_node_type type, uint64_t cookie, uint64_t size) {
    copy_string(node->name, name, VFS_NAME_MAX);
    node->type = type;
    node->size = size;
    node->cookie = cookie;
    node->parent = parent->cookie;
    node->fs = volume;
    node->ops = fat32_vfs_ops();
}

static int fat32_create(void *fs, const struct vfs_node *parent,
                        const char *name, struct vfs_node *node) {
    struct fat32_volume *volume = fs;
    if (!volume->writable) {
        return -ECHOS_EROFS;
    }

    uint64_t flags;
    fs_lock_acquire(&flags);
    struct dir_slot slot;
    int status = dir_add(volume, (uint32_t)parent->cookie, name,
                         FAT32_ATTR_ARCHIVE, 0, 0, &slot, NULL);
    if (status == 0 && !fat32_sync(volume)) {
        status = -ECHOS_EIO;
    }
    fs_lock_release(flags);

    if (status == 0) {
        node_fill(volume, node, parent, name, VFS_NODE_FILE, 0, 0);
    }
    return status;
}

/* Build one 32-byte entry for "." or "..". */
static void dot_entry(uint8_t *raw, const char *name, uint32_t cluster) {
    for (uint32_t i = 0; i < FAT32_DIR_ENTRY; i++) {
        raw[i] = 0;
    }
    for (uint32_t i = 0; i < 8; i++) {
        raw[i] = ' ';
    }
    for (uint32_t i = 0; name[i] != '\0' && i < 8; i++) {
        raw[i] = (uint8_t)name[i];
    }
    for (uint32_t i = 8; i < 11; i++) {
        raw[i] = ' ';
    }
    raw[11] = FAT32_ATTR_DIRECTORY;
    entry_set_first_cluster(raw, cluster);
}

static int fat32_mkdir(void *fs, const struct vfs_node *parent,
                       const char *name, struct vfs_node *node) {
    struct fat32_volume *volume = fs;
    if (!volume->writable) {
        return -ECHOS_EROFS;
    }

    uint64_t flags;
    fs_lock_acquire(&flags);

    int status = validate_name(name);
    if (status < 0) {
        fs_lock_release(flags);
        return status;
    }

    /* The name is checked for duplicates before a cluster is spent on it. */
    struct entry_info existing;
    bool found = false;
    if (!dir_find(volume, (uint32_t)parent->cookie, name, &existing, &found)) {
        fs_lock_release(flags);
        return -ECHOS_EIO;
    }
    if (found) {
        fs_lock_release(flags);
        return -ECHOS_EEXIST;
    }

    uint32_t fresh = 0;
    status = fat_alloc_cluster(volume, &fresh);
    if (status < 0) {
        fs_lock_release(flags);
        return status;
    }

    /* "." names the new cluster, ".." the parent (0 when the parent is root,
     * which is how FAT32 spells the root's own parent). */
    if (!read_cluster(volume, fresh)) {
        (void)free_chain(volume, fresh);
        fs_lock_release(flags);
        return -ECHOS_EIO;
    }
    uint8_t entry[FAT32_DIR_ENTRY];
    uint32_t parent_cluster = (uint32_t)parent->cookie;
    if (parent_cluster == volume->root_cluster) {
        parent_cluster = 0;
    }
    dot_entry(entry, ".", fresh);
    for (uint32_t i = 0; i < FAT32_DIR_ENTRY; i++) {
        cluster_buffer[i] = entry[i];
    }
    dot_entry(entry, "..", parent_cluster);
    for (uint32_t i = 0; i < FAT32_DIR_ENTRY; i++) {
        cluster_buffer[FAT32_DIR_ENTRY + i] = entry[i];
    }
    if (!write_cluster(volume, fresh)) {
        (void)free_chain(volume, fresh);
        fs_lock_release(flags);
        return -ECHOS_EIO;
    }

    struct dir_slot slot;
    status = dir_add(volume, (uint32_t)parent->cookie, name, FAT32_ATTR_DIRECTORY,
                     fresh, 0, &slot, NULL);
    if (status < 0) {
        (void)free_chain(volume, fresh);
        fs_lock_release(flags);
        return status;
    }
    if (!fat32_sync(volume)) {
        status = -ECHOS_EIO;
    }
    fs_lock_release(flags);

    if (status == 0) {
        node_fill(volume, node, parent, name, VFS_NODE_DIRECTORY, fresh, 0);
    }
    return status;
}

static int fat32_remove(void *fs, const struct vfs_node *parent,
                        const char *name, bool directory) {
    struct fat32_volume *volume = fs;
    if (!volume->writable) {
        return -ECHOS_EROFS;
    }

    uint64_t flags;
    fs_lock_acquire(&flags);

    struct entry_info info;
    bool found = false;
    int status = 0;
    if (!dir_find(volume, (uint32_t)parent->cookie, name, &info, &found) ||
        !found) {
        status = -ECHOS_ENOENT;
        goto done;
    }

    bool is_directory = (info.attributes & FAT32_ATTR_DIRECTORY) != 0;
    if (directory && !is_directory) {
        status = -ECHOS_ENOTDIR;
        goto done;
    }
    if (!directory && is_directory) {
        status = -ECHOS_EISDIR;
        goto done;
    }
    if (is_directory && !dir_is_empty(volume, info.first_cluster)) {
        status = -ECHOS_ENOTEMPTY;
        goto done;
    }

    /*
     * Delete the name before releasing the clusters. A crash in between leaks
     * space; the opposite order would leave a live entry naming freed
     * clusters, which is corruption.
     */
    status = dir_mark_deleted(volume, info.first_slot, info.lfn_count + 1);
    if (status < 0) {
        goto done;
    }
    /* A file's data chain and a directory's own cluster chain are freed the
     * same way: exactly once, from the first cluster in the entry. */
    status = free_chain(volume, info.first_cluster);
    if (status < 0) {
        goto done;
    }
    if (!fat32_sync(volume)) {
        status = -ECHOS_EIO;
    }

done:
    fs_lock_release(flags);
    return status;
}

static int fat32_unlink(void *fs, const struct vfs_node *parent,
                        const char *name) {
    return fat32_remove(fs, parent, name, false);
}

static int fat32_rmdir(void *fs, const struct vfs_node *parent,
                       const char *name) {
    return fat32_remove(fs, parent, name, true);
}

static int fat32_rename(void *fs, const struct vfs_node *parent,
                        const char *from, const char *to) {
    struct fat32_volume *volume = fs;
    if (!volume->writable) {
        return -ECHOS_EROFS;
    }
    int status = validate_name(to);
    if (status < 0) {
        return status;
    }

    uint64_t flags;
    fs_lock_acquire(&flags);

    struct entry_info info;
    bool found = false;
    if (!dir_find(volume, (uint32_t)parent->cookie, from, &info, &found) ||
        !found) {
        fs_lock_release(flags);
        return -ECHOS_ENOENT;
    }

    /*
     * The new entry is written before the old one is removed and the cluster
     * chain is never touched, so a failure leaves the original name intact
     * with, at worst, a duplicate entry that still names real data. A rename
     * never allocates a cluster for the target file.
     */
    struct dir_slot slot;
    status = dir_add(volume, (uint32_t)parent->cookie, to, info.attributes,
                     info.first_cluster, info.size, &slot, NULL);
    if (status < 0) {
        fs_lock_release(flags);
        return status;
    }
    status = dir_mark_deleted(volume, info.first_slot, info.lfn_count + 1);
    if (status == 0 && !fat32_sync(volume)) {
        status = -ECHOS_EIO;
    }
    fs_lock_release(flags);
    return status;
}

static int fat32_sync_op(void *fs) {
    struct fat32_volume *volume = fs;
    return fat32_sync(volume) ? 0 : -ECHOS_EIO;
}

static const struct vfs_ops fat32_ops = {
    .root = fat32_root,
    .lookup = fat32_lookup,
    .read = fat32_read,
    .readdir = fat32_readdir,
    .write = fat32_write,
    .append = fat32_append,
    .truncate = fat32_truncate,
    .create = fat32_create,
    .mkdir = fat32_mkdir,
    .unlink = fat32_unlink,
    .rmdir = fat32_rmdir,
    .rename = fat32_rename,
    .sync = fat32_sync_op,
};

const struct vfs_ops *fat32_vfs_ops(void) {
    return &fat32_ops;
}
