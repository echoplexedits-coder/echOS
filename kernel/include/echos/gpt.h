/* EchOS — GPT partition table parsing. */

#ifndef ECHOS_GPT_H
#define ECHOS_GPT_H

#include <echos/types.h>
#include <echos/block.h>

#define GPT_SIGNATURE "EFI PART"
#define GPT_HEADER_SIZE 92
#define GPT_ENTRY_MIN_SIZE 128
#define GPT_MAX_TRACKED 16
#define GPT_MAX_ENTRIES 128

struct gpt_header {
    char signature[8];
    uint32_t revision;
    uint32_t header_size;
    uint32_t crc32;
    uint32_t reserved;
    uint64_t current_lba;
    uint64_t backup_lba;
    uint64_t first_usable_lba;
    uint64_t last_usable_lba;
    uint8_t disk_guid[16];
    uint64_t partition_entry_lba;
    uint32_t num_partition_entries;
    uint32_t partition_entry_size;
    uint32_t partition_entry_crc32;
} __attribute__((packed));

struct gpt_partition_entry {
    uint8_t type_guid[16];
    uint8_t unique_guid[16];
    uint64_t first_lba;
    uint64_t last_lba;
    uint64_t attributes;
    uint16_t name[36]; /* UTF-16LE */
} __attribute__((packed));

/* GPT partition type GUIDs, in on-disk byte order. */
#define GPT_TYPE_EFI_SYSTEM_BYTES \
    0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, \
    0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
#define GPT_TYPE_LINUX_FS_BYTES \
    0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47, \
    0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4

/* Parse the primary GPT, falling back to the backup header. */
bool gpt_parse(struct block_device *disk);
uint64_t gpt_partition_count(void);
struct gpt_partition_entry *gpt_partition_at(uint64_t index);
bool gpt_find_type(const uint8_t type_guid[16], struct gpt_partition_entry **out);
/* Decode a partition's UTF-16LE name into ASCII (truncating safely). */
void gpt_partition_name(const struct gpt_partition_entry *entry, char *out,
                        uint64_t max);
void gpt_print_partitions(void);

/* CRC-32 (IEEE 802.3), exposed because the self-test checks it too. */
uint32_t gpt_crc32(const void *data, uint64_t length);

/* Self-test on a synthetic in-memory disk; no hardware needed. */
bool gpt_self_test(void);

#endif /* ECHOS_GPT_H */
