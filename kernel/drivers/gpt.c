/*
 * EchOS — GPT partition table parsing.
 *
 * Reads the primary header at LBA 1 and validates it (signature, header size,
 * header CRC, entry count and entry size). A valid header is not enough: the
 * partition entry array is CRC-checked as well, so a truncated or corrupted
 * table is rejected instead of being reported as a smaller one. When the
 * primary header is unusable the backup header at the last LBA is tried.
 */

#include <echos/gpt.h>
#include <echos/block.h>
#include <echos/types.h>
#include <echos/kprintf.h>

#define GPT_SECTOR 512
#define GPT_ENTRY_BYTES (GPT_MAX_ENTRIES * GPT_ENTRY_MIN_SIZE)

static struct gpt_partition_entry partitions[GPT_MAX_TRACKED];
static uint64_t partition_count;
static uint8_t entry_bytes[GPT_ENTRY_BYTES];

static void kcopy(void *dst, const void *src, uint64_t n) {
    uint8_t *d = dst;
    const uint8_t *s = src;
    for (uint64_t i = 0; i < n; i++) d[i] = s[i];
}

static bool signature_ok(const char *sig) {
    static const char expected[8] = {'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T'};
    for (int i = 0; i < 8; i++) {
        if (sig[i] != expected[i]) return false;
    }
    return true;
}

uint32_t gpt_crc32(const void *data, uint64_t length) {
    const uint8_t *bytes = data;
    uint32_t crc = 0xFFFFFFFFu;
    for (uint64_t i = 0; i < length; i++) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 1u) {
                crc = (crc >> 1) ^ 0xEDB88320u;
            } else {
                crc >>= 1;
            }
        }
    }
    return ~crc;
}

/* Read and validate the header at `lba`. */
static bool load_header(struct block_device *disk, uint64_t lba,
                        struct gpt_header *out, uint32_t *entry_crc) {
    uint8_t sector[GPT_SECTOR];
    if (!block_read(disk, lba, 1, sector)) return false;

    const struct gpt_header *header = (const struct gpt_header *)sector;
    if (!signature_ok(header->signature)) return false;
    if (header->header_size < GPT_HEADER_SIZE ||
        header->header_size > GPT_SECTOR) {
        return false;
    }

    /* CRC covers header_size bytes with the CRC field itself zeroed. */
    uint8_t copy[GPT_SECTOR];
    kcopy(copy, sector, GPT_SECTOR);
    copy[16] = 0;
    copy[17] = 0;
    copy[18] = 0;
    copy[19] = 0;
    if (gpt_crc32(copy, header->header_size) != header->crc32) return false;

    if (header->num_partition_entries == 0 ||
        header->num_partition_entries > GPT_MAX_ENTRIES) {
        return false;
    }
    if (header->partition_entry_size < GPT_ENTRY_MIN_SIZE ||
        header->partition_entry_size > GPT_SECTOR ||
        (header->partition_entry_size % GPT_ENTRY_MIN_SIZE) != 0) {
        return false;
    }

    uint64_t entry_bytes_total =
        (uint64_t)header->num_partition_entries * header->partition_entry_size;
    uint64_t entry_sectors = (entry_bytes_total + GPT_SECTOR - 1) / GPT_SECTOR;
    if (header->partition_entry_lba == 0 ||
        header->partition_entry_lba + entry_sectors > disk->sector_count) {
        return false;
    }

    kcopy(out, sector, sizeof(*out));
    *entry_crc = header->partition_entry_crc32;
    return true;
}

static bool empty_guid(const uint8_t guid[16]) {
    for (int i = 0; i < 16; i++) {
        if (guid[i] != 0) return false;
    }
    return true;
}

bool gpt_parse(struct block_device *disk) {
    partition_count = 0;
    if (disk == NULL || disk->sector_size != GPT_SECTOR ||
        disk->sector_count < 34) {
        return false;
    }

    struct gpt_header header;
    uint32_t entry_crc = 0;
    bool primary = load_header(disk, 1, &header, &entry_crc);

    if (!primary) {
        /* Fall back to the backup header at the last sector. */
        uint64_t backup_lba = disk->sector_count - 1;
        if (!load_header(disk, backup_lba, &header, &entry_crc)) {
            return false;
        }
    }

    uint64_t total = (uint64_t)header.num_partition_entries *
                     header.partition_entry_size;
    if (total > GPT_ENTRY_BYTES) return false;
    uint64_t sectors = (total + GPT_SECTOR - 1) / GPT_SECTOR;
    if (!block_read(disk, header.partition_entry_lba, (uint32_t)sectors,
                    entry_bytes)) {
        return false;
    }

    if (gpt_crc32(entry_bytes, total) != entry_crc) {
        kprintf("GPT         : partition entry CRC mismatch\n");
        return false;
    }

    for (uint32_t i = 0; i < header.num_partition_entries; i++) {
        const struct gpt_partition_entry *entry =
            (const struct gpt_partition_entry *)(entry_bytes +
                                                 (uint64_t)i * header.partition_entry_size);
        if (empty_guid(entry->type_guid)) continue;
        if (entry->first_lba > entry->last_lba) continue;
        if (partition_count < GPT_MAX_TRACKED) {
            kcopy(&partitions[partition_count], entry, GPT_ENTRY_MIN_SIZE);
            partition_count++;
        }
    }

    return partition_count > 0;
}

uint64_t gpt_partition_count(void) { return partition_count; }

struct gpt_partition_entry *gpt_partition_at(uint64_t index) {
    if (index >= partition_count) return NULL;
    return &partitions[index];
}

bool gpt_find_type(const uint8_t type_guid[16], struct gpt_partition_entry **out) {
    for (uint64_t i = 0; i < partition_count; i++) {
        bool match = true;
        for (int b = 0; b < 16; b++) {
            if (partitions[i].type_guid[b] != type_guid[b]) {
                match = false;
                break;
            }
        }
        if (match) {
            if (out != NULL) *out = &partitions[i];
            return true;
        }
    }
    return false;
}

void gpt_partition_name(const struct gpt_partition_entry *entry, char *out,
                        uint64_t max) {
    if (out == NULL || max == 0) return;
    uint64_t written = 0;
    for (uint64_t i = 0; i < 36 && written + 1 < max; i++) {
        uint16_t code = entry->name[i];
        if (code == 0) break;
        out[written++] = (code < 0x80) ? (char)code : '?';
    }
    out[written] = '\0';
}

void gpt_print_partitions(void) {
    kprintf("GPT         : %llu partition(s)\n", partition_count);
    for (uint64_t i = 0; i < partition_count; i++) {
        char name[37];
        gpt_partition_name(&partitions[i], name, sizeof(name));
        kprintf("  %llu: LBA %llu-%llu \"%s\"\n", i,
                partitions[i].first_lba, partitions[i].last_lba,
                name[0] != '\0' ? name : "(unnamed)");
    }
}

/* ---- self test -------------------------------------------------------- */

struct mem_disk {
    struct block_device device;
    uint8_t *data;
};

static bool mem_read(struct block_device *device, uint64_t lba, uint32_t count,
                     void *buffer) {
    struct mem_disk *disk = (struct mem_disk *)device->driver_data;
    uint8_t *out = buffer;
    uint64_t offset = lba * GPT_SECTOR;
    if (offset + (uint64_t)count * GPT_SECTOR > 34ull * GPT_SECTOR) return false;
    for (uint64_t i = 0; i < (uint64_t)count * GPT_SECTOR; i++) {
        out[i] = disk->data[offset + i];
    }
    return true;
}

static bool mem_write(struct block_device *device, uint64_t lba, uint32_t count,
                      const void *buffer) {
    struct mem_disk *disk = (struct mem_disk *)device->driver_data;
    const uint8_t *in = buffer;
    uint64_t offset = lba * GPT_SECTOR;
    if (offset + (uint64_t)count * GPT_SECTOR > 34ull * GPT_SECTOR) return false;
    for (uint64_t i = 0; i < (uint64_t)count * GPT_SECTOR; i++) {
        disk->data[offset + i] = in[i];
    }
    return true;
}

static uint8_t test_disk_bytes[34 * GPT_SECTOR];
static struct mem_disk test_disk;

bool gpt_self_test(void) {
    /* CRC-32 known vector: CRC of "123456789" is 0xCBF43926. */
    static const char check[] = "123456789";
    if (gpt_crc32(check, 9) != 0xCBF43926u) return false;

    for (uint64_t i = 0; i < sizeof(test_disk_bytes); i++) test_disk_bytes[i] = 0;

    test_disk.data = test_disk_bytes;
    test_disk.device.name = "gpt-test";
    test_disk.device.sector_count = 34;
    test_disk.device.sector_size = GPT_SECTOR;
    test_disk.device.read = mem_read;
    test_disk.device.write = mem_write;
    test_disk.device.flush = NULL;
    test_disk.device.driver_data = &test_disk;

    /* Header at LBA 1. */
    struct gpt_header *header = (struct gpt_header *)(test_disk_bytes + GPT_SECTOR);
    kcopy(header->signature, "EFI PART", 8);
    header->revision = 0x00010000u;
    header->header_size = GPT_HEADER_SIZE;
    header->crc32 = 0;
    header->reserved = 0;
    header->current_lba = 1;
    header->backup_lba = 33;
    header->first_usable_lba = 64;
    header->last_usable_lba = 4095;
    for (int i = 0; i < 16; i++) header->disk_guid[i] = (uint8_t)(0xA0 + i);
    header->partition_entry_lba = 2;
    header->num_partition_entries = 128;
    header->partition_entry_size = GPT_ENTRY_MIN_SIZE;
    header->partition_entry_crc32 = 0;

    /* One Linux partition at entries LBA 2. */
    struct gpt_partition_entry *entry =
        (struct gpt_partition_entry *)(test_disk_bytes + 2 * GPT_SECTOR);
    static const uint8_t linux_type[16] = {GPT_TYPE_LINUX_FS_BYTES};
    kcopy(entry->type_guid, linux_type, 16);
    for (int i = 0; i < 16; i++) entry->unique_guid[i] = (uint8_t)(0x10 + i);
    entry->first_lba = 2048;
    entry->last_lba = 4095;
    entry->attributes = 0;
    static const char name[] = "EchOS Root";
    for (int i = 0; i < 36; i++) {
        entry->name[i] = (uint16_t)((uint64_t)i < sizeof(name) ? name[i] : 0);
    }

    uint32_t entries_len = 128 * GPT_ENTRY_MIN_SIZE;
    header->partition_entry_crc32 =
        gpt_crc32(test_disk_bytes + 2 * GPT_SECTOR, entries_len);

    /* Header CRC with its own field zeroed. */
    header->crc32 = 0;
    header->crc32 = gpt_crc32(header, GPT_HEADER_SIZE);

    if (!gpt_parse(&test_disk.device)) return false;
    if (gpt_partition_count() != 1) return false;

    struct gpt_partition_entry *found = gpt_partition_at(0);
    if (found == NULL) return false;
    if (found->first_lba != 2048 || found->last_lba != 4095) return false;

    char decoded[37];
    gpt_partition_name(found, decoded, sizeof(decoded));
    static const char expected[] = "EchOS Root";
    for (int i = 0; i < 11; i++) {
        if (decoded[i] != expected[i]) return false;
    }
    if (decoded[10] != '\0') return false;

    struct gpt_partition_entry *by_type = NULL;
    if (!gpt_find_type(linux_type, &by_type) || by_type != found) return false;

    /* A corrupted header must be rejected (the backup sector is zeroed too). */
    header->crc32 ^= 0xFFFFFFFFu;
    if (gpt_parse(&test_disk.device)) return false;
    header->crc32 ^= 0xFFFFFFFFu;

    /* Restore and confirm it parses again. */
    if (!gpt_parse(&test_disk.device) || gpt_partition_count() != 1) return false;

    kprintf("SELFTEST    : gpt crc/header/entries/name ok\n");
    return true;
}
