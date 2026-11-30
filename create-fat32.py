#!/usr/bin/env python3
"""Create a 64MB FAT32 test disk image for EchOS."""

import struct
import os

SECTOR_SIZE = 512
TOTAL_SIZE_BYTES = 64 * 1024 * 1024  # 64MB
TOTAL_SECTORS = TOTAL_SIZE_BYTES // SECTOR_SIZE  # 131072
SECTORS_PER_CLUSTER = 8
IMAGE_PATH = "test_disk.img"


def write_u16_le(data, offset, value):
    data[offset] = value & 0xFF
    data[offset + 1] = (value >> 8) & 0xFF


def write_u32_le(data, offset, value):
    data[offset] = value & 0xFF
    data[offset + 1] = (value >> 8) & 0xFF
    data[offset + 2] = (value >> 16) & 0xFF
    data[offset + 3] = (value >> 24) & 0xFF


# ========== Create image_data as bytearray ==========
image_data = bytearray(TOTAL_SIZE_BYTES)
print(f"image_data size: {len(image_data)} (expected {TOTAL_SIZE_BYTES})")

# ========== Build BPB directly into image_data[0:512] ==========

# Offset 0-2: Jump instruction
image_data[0] = 0xEB
image_data[1] = 0x3C
image_data[2] = 0x90

# Offset 3-10: OEM name (must be exactly 8 bytes!)
image_data[3:11] = b"ECHOS   "  # ECHOS + 3 spaces = 8 bytes

# Offset 11-12: Bytes per sector (uint16, must be 512)
write_u16_le(image_data, 11, 512)

# Offset 13: Sectors per cluster (uint8)
image_data[13] = SECTORS_PER_CLUSTER

# Offset 14-15: Reserved sectors (uint16)
write_u16_le(image_data, 14, 32)

# Offset 16: FAT count (uint8)
image_data[16] = 2

# Offset 17-18: Root directory entries (uint16, must be 0)
write_u16_le(image_data, 17, 0)

# Offset 19-20: Total sectors 16 (uint16, set 0)
write_u16_le(image_data, 19, 0)

# Offset 21: Sectors per FAT16 (must be 0)
image_data[21] = 0

# Offset 22-23: Flags (uint16)
write_u16_le(image_data, 22, 0)

# Offset 24-27: Root cluster (uint32, must be >= 2)
write_u32_le(image_data, 24, 2)

# Offset 28-29: FSInfo sector (uint16)
write_u16_le(image_data, 28, 1)

# Offset 30-31: Backup sector (uint16)
write_u16_le(image_data, 30, 6)

# Offset 32-35: Total sectors 32 (uint32, MUST be 131072)
write_u32_le(image_data, 32, 131072)

# Offset 36-39: FAT size 32 (uint32) - CRITICAL at offset 36
write_u32_le(image_data, 36, 16384)

# Offset 40-43: Not used in this layout (skip hidden sectors)

# Offset 44-47: Root cluster (uint32) - also stored here for fat32_mount()
write_u32_le(image_data, 44, 2)

# Offset 510-511: Boot signature (0x55 0xAA)
image_data[510] = 0x55
image_data[511] = 0xAA

# ========== Verify BPB in memory ==========
total32_val = struct.unpack_from('<I', image_data, 32)[0]
fat_size32_val = struct.unpack_from('<I', image_data, 36)[0]
root_cluster_val = struct.unpack_from('<I', image_data, 24)[0]
root_cluster_44_val = struct.unpack_from('<I', image_data, 44)[0]
bs_val = struct.unpack_from('<H', image_data, 11)[0]
spc_val = image_data[13]
res_val = struct.unpack_from('<H', image_data, 14)[0]
fat_count_val = image_data[16]
root_entries_val = struct.unpack_from('<H', image_data, 17)[0]
total16_val = struct.unpack_from('<H', image_data, 19)[0]

print(f"\nBPB verification in memory:")
all_mem_ok = True
checks = [
    ("Bytes/s", bs_val, 512),
    ("SPC", spc_val, 8),
    ("Reserved", res_val, 32),
    ("FAT count", fat_count_val, 2),
    ("Root entries", root_entries_val, 0),
    ("Total16", total16_val, 0),
    ("Total32", total32_val, 131072),
    ("FAT size32", fat_size32_val, 16384),
    ("Root cluster (offset 24)", root_cluster_val, 2),
    ("Root cluster (offset 44)", root_cluster_44_val, 2),
]
for name, actual, expected in checks:
    ok = actual == expected
    all_mem_ok = all_mem_ok and ok
    print(f"  {name:16s}: {actual} (expected {expected}) {'OK' if ok else 'FAIL'}")

print(f"  Boot sig: 0x{image_data[510]:02x} 0x{image_data[511]:02x}")
print(f"  Memory BPB {'OK' if all_mem_ok else 'FAIL'}")

# ========== Build FAT table data ==========
fat_size_32 = 16384
fat_size_bytes = fat_size_32 * SECTOR_SIZE
fat_data = bytearray(fat_size_bytes)

# Entry 0: media descriptor (0xF8 indicates FAT with hard disk)
write_u32_le(fat_data, 0, 0xF8000000)
# Entry 1: reserved
write_u32_le(fat_data, 4, 0xFFFFFFFF)
# Entries 2 onwards are free (already 0 from bytearray)

# ========== Write FAT1 sectors (sectors 32 through 32+16384-1) ==========
# FAT1 starts at sector 32, offset 32*512 = 16384
for fat_sector in range(fat_size_32):
    dst = 32 * SECTOR_SIZE + fat_sector * SECTOR_SIZE  # start at sector 32
    src = fat_sector * SECTOR_SIZE
    remaining = min(SECTOR_SIZE, len(fat_data) - src)
    image_data[dst:dst+remaining] = fat_data[src:src+remaining]

# ========== Write FAT2 sectors (sectors 32+16384 through 32+2*16384-1) ==========
# FAT2 starts at sector 32 + fat_size_32 = sector 16416
for fat2_sector in range(fat_size_32):
    dst = (32 + fat_size_32 + fat2_sector) * SECTOR_SIZE
    src = fat2_sector * SECTOR_SIZE
    remaining = min(SECTOR_SIZE, len(fat_data) - src)
    image_data[dst:dst+remaining] = fat_data[src:src+remaining]

# ========== Write root directory cluster at data start (sector 32800) ==========
DATA_START_SECTOR = 32 + 2 * fat_size_32  # 32 + 32768 = 32800
# Root cluster occupies sectors 32800-32807 (8 sectors = 1 cluster)
root_cluster_data = bytearray(SECTORS_PER_CLUSTER * SECTOR_SIZE)  # 4096 bytes

# "." entry at offset 0 in cluster (32-byte entry)
bp = bytearray(32)
bp[0] = 0x2E  # name[0] = '.'
bp[1] = 0x20; bp[2] = 0x20; bp[3] = 0x20; bp[4] = 0x20; bp[5] = 0x20; bp[6] = 0x20; bp[7] = 0x20
bp[8] = 0x20; bp[9] = 0x20; bp[10] = 0x20
bp[11] = 0x10  # attributes = directory
write_u16_le(bp, 14, 0)  # creation_time
write_u16_le(bp, 16, 0)  # creation_date
write_u16_le(bp, 18, 0)  # access_date
write_u16_le(bp, 20, 0)  # cluster_high
write_u16_le(bp, 22, 0)  # modification_time
write_u16_le(bp, 24, 0)  # modification_date
write_u16_le(bp, 26, 0)  # cluster_low
write_u32_le(bp, 28, 0)  # size
root_cluster_data[0:32] = bp

# ".." entry at offset 32 in cluster
bp2 = bytearray(32)
bp2[0] = 0x2E; bp2[1] = 0x2E; bp2[2] = 0x20; bp2[3] = 0x20; bp2[4] = 0x20; bp2[5] = 0x20; bp2[6] = 0x20; bp2[7] = 0x20
bp2[8] = 0x20; bp2[9] = 0x20; bp2[10] = 0x20
bp2[11] = 0x10  # attributes = directory
write_u16_le(bp2, 14, 0)  # creation_time
write_u16_le(bp2, 16, 0)  # creation_date
write_u16_le(bp2, 18, 0)  # access_date
write_u16_le(bp2, 20, 2)  # cluster_low = 2
write_u16_le(bp2, 22, 0)  # modification_time
write_u16_le(bp2, 24, 0)  # modification_date
write_u32_le(bp2, 28, 0)  # size
root_cluster_data[32:64] = bp2

dst = DATA_START_SECTOR * SECTOR_SIZE
print(f"Writing root cluster data at offset {dst} (sector {DATA_START_SECTOR})")
image_data[dst:dst+len(root_cluster_data)] = root_cluster_data

# ========== Write remaining clusters as zeros (free data space) ==========
# Data starts after root cluster: sector 32808 (32800 + 8)
FREE_DATA_START_SECTOR = DATA_START_SECTOR + SECTORS_PER_CLUSTER  # 32808
bytes_per_cluster = SECTORS_PER_CLUSTER * SECTOR_SIZE  # 4096

# Total data sectors: total - reserved - 2*FAT - root
total_data_sectors = TOTAL_SECTORS - 32 - 2 * fat_size_32 - SECTORS_PER_CLUSTER
# = 131072 - 32 - 32768 - 8 = 98264 data sectors
# Total clusters (including root): total_data_sectors // SECTORS_PER_CLUSTER
# = 98264 // 8 = 12283 clusters total (including root at cluster 2)
# Free clusters: 12283 - 1 (root) = 12282
remaining_clusters = total_data_sectors // SECTORS_PER_CLUSTER - 1  # 12282

total_free_bytes = remaining_clusters * bytes_per_cluster
free_dst = FREE_DATA_START_SECTOR * SECTOR_SIZE
print(f"Free data: start_sector={FREE_DATA_START_SECTOR}, dst_offset={free_dst}")
print(f"  remaining_clusters={remaining_clusters}, total_free_bytes={total_free_bytes}")
print(f"  image_data len={len(image_data)}, file end would be at {free_dst + total_free_bytes}")

image_data[free_dst:free_dst + total_free_bytes] = b'\x00' * total_free_bytes

# ========== Write to file ==========
with open(IMAGE_PATH, 'wb') as f:
    written = f.write(bytes(image_data))

actual_size = os.path.getsize(IMAGE_PATH)
print(f"\nDisk image written: {IMAGE_PATH}")
print(f"Bytes written by f.write: {written}")
print(f"Size: {actual_size} bytes (expected {TOTAL_SIZE_BYTES})")
print(f"Size match: {'OK' if actual_size == TOTAL_SIZE_BYTES else 'DIFF: ' + str(actual_size - TOTAL_SIZE_BYTES)}")

# ========== Verify from file ==========
print("\nVerification after write from file:")
with open(IMAGE_PATH, 'rb') as f:
    vpb = f.read(512)
    checks = [
        ("Bytes/s at 11", 11, 512, False),
        ("SPC at 13", 13, 8, False),
        ("Reserved at 14", 14, 32, False),
        ("FAT count at 16", 16, 2, False),
        ("Root entries at 17", 17, 0, False),
        ("Total16 at 19", 19, 0, False),
        ("Total32 at 32", 32, 131072, True),
        ("FAT size32 at 36", 36, 16384, True),
        ("Root cluster at 24", 24, 2, True),
        ("Root cluster at 44", 44, 2, True),
        ("Boot sig at 510", 510, 0x55, False),  # low byte
        ("Boot sig at 511", 511, 0xAA, False),  # high byte
    ]
    all_ok = True
    for name, offset, expected, is_uint32 in checks:
        try:
            if is_uint32:
                actual = struct.unpack_from('<I', vpb, offset)[0]
            else:
                actual = struct.unpack_from('<H', vpb, offset)[0] if not isinstance(expected, int) or expected > 256 else vpb[offset]
            # Handle single byte check
            if offset == 510:
                actual = vpb[510]
            elif offset == 511:
                actual = vpb[511]
            ok = actual == expected
            all_ok = all_ok and ok
            status = "OK" if ok else f"FAIL (got {actual})"
            print(f"  {name:16s} at offset {offset}: {status}")
        except struct.error as e:
            all_ok = False
            print(f"  {name:16s} at offset {offset}: ERROR - {e}")

    if all_ok:
        print("\nAll BPB checks PASSED!")
    else:
        print("\nSome BPB checks FAILED!")