/* EchOS — GPT partition table parsing. */

#include <echos/gpt.h>
#include <echos/block.h>
#include <echos/types.h>
#include <echos/kprintf.h>
#include <echos/heap.h>

static struct gpt_partition_entry partitions[16];
static uint64_t partition_count = 0;

static bool read_sector(struct block_device *disk, uint64_t lba, void *buffer) {
    return block_read(disk, lba, 1, buffer) == 0;
}

bool gpt_parse(struct block_device *disk) {
    if (disk == NULL || disk->sector_count < 34) {
        return false;
    }
    
    /* Read GPT header (LBA 1). */
    uint8_t header_buf[512];
    if (!read_sector(disk, 1, header_buf)) {
        return false;
    }
    
    struct gpt_header *header = (struct gpt_header *)header_buf;
    
    /* Validate signature. */
    if (header->signature[0] != 'E' || header->signature[1] != 'F' ||
        header->signature[2] != 'I' || header->signature[3] != ' ' ||
        header->signature[4] != 'P' || header->signature[5] != 'A' ||
        header->signature[6] != 'R' || header->signature[7] != 'T') {
        return false;
    }
    
    if (header->num_partition_entries == 0 ||
        header->num_partition_entries > 128) {
        return false;
    }
    
    partition_count = 0;
    
    /* Read partition entries. */
    uint64_t entry_lba = header->partition_entry_lba;
    uint32_t entry_size = header->partition_entry_size;
    if (entry_size < GPT_ENTRY_SIZE) entry_size = GPT_ENTRY_SIZE;
    
    uint64_t entries_per_sector = 512 / entry_size;
    uint64_t total_entries = header->num_partition_entries;
    uint64_t entries_read = 0;
    
    for (uint64_t sector = 0; sector < (total_entries + entries_per_sector - 1) / entries_per_sector && partition_count < 16; sector++) {
        uint8_t sector_buf[512];
        if (!read_sector(disk, entry_lba + sector, sector_buf)) {
            break;
        }
        
        for (uint64_t i = 0; i < entries_per_sector && entries_read < total_entries; i++) {
            struct gpt_partition_entry *entry = 
                (struct gpt_partition_entry *)(sector_buf + i * entry_size);
            
            /* Check if entry is empty (all zeros). */
            bool empty = true;
            for (int j = 0; j < 16; j++) {
                if (entry->type_guid[j] != 0) { empty = false; break; }
            }
            if (empty) {
                entries_read++;
                continue;
            }
            
            if (partition_count < 16) {
                partitions[partition_count] = *entry;
                partition_count++;
            }
            entries_read++;
        }
    }
    
    kprintf("GPT         : %llu partitions found\n", partition_count);
    return partition_count > 0;
}

uint64_t gpt_partition_count(void) {
    return partition_count;
}

struct gpt_partition_entry *gpt_partition_at(uint64_t index) {
    if (index >= partition_count) return NULL;
    return &partitions[index];
}

void gpt_print_partitions(void) {
    kprintf("GPT partitions: %llu\n", partition_count);
    for (uint64_t i = 0; i < partition_count; i++) {
        kprintf("  %llu: LBA %llu-%llu\n", i,
                partitions[i].first_lba, partitions[i].last_lba);
    }
}
