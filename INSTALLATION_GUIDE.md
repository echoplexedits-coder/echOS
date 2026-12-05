# EchOS Installation Guide

## Quick Start (QEMU)

### Prerequisites
- QEMU (qemu-system-x86_64)
- OVMF firmware (for UEFI testing)

### Boot in QEMU (BIOS)
```sh
qemu-system-x86_64 -cdrom build/echos.iso -m 512M
```

### Boot in QEMU (UEFI)
```sh
qemu-system-x86_64 -cdrom build/echos.iso -m 512M \
    -bios /usr/share/ovmf/OVMF.fd
```

### With test disk (for filesystem access)
```sh
qemu-system-x86_64 -cdrom build/echos.iso -m 512M \
    -drive file=build/testdisk.img,format=raw,if=none,id=disk \
    -device ide-hd,drive=disk
```

## Installation to Disk

**Note: The installer is not yet implemented.** To install EchOS to a disk image:

1. Create a disk image:
```sh
qemu-img create -f raw echos-disk.img 256M
```

2. Format as FAT32 (using mtools or similar):
```sh
mkfs.fat -F 32 echos-disk.img
```

3. Copy system files to the disk image using mtools:
```sh
mcopy -i echos-disk.img build/echos.elf ::/boot/
# Copy user programs
for f in build/user/bin/*.ELF; do
    mcopy -i echos-disk.img "$f" ::/BIN/
done
```

4. Boot from the disk:
```sh
qemu-system-x86_64 -drive file=echos-disk.img,format=raw -m 512M
```

## Persistent Storage

EchOS uses FAT32 for persistent storage. User files written to the filesystem survive reboots when using a persistent disk image (not the ISO, which is read-only).

### Verifying Persistence
```sh
# Write a file
echo "test" > /tmp/test.txt
# Reboot QEMU
# Check the file still exists
cat /tmp/test.txt
```

## Recovery

If the system fails to boot:
1. Boot from the ISO (recovery mode not yet implemented)
2. Use the serial console for diagnostics
3. Check QEMU logs for error messages

## Troubleshooting

### No display
- Use `-display none -serial stdio` for serial-only output
- The framebuffer console requires a 32-bit RGB framebuffer

### Boot failure
- Ensure the ISO is not corrupted (verify SHA-256)
- Try BIOS mode if UEFI fails (or vice versa)
- Check QEMU version (8.2.2 tested)

### Filesystem errors
- The FAT32 volume must be valid (BPB, FAT chains, directory entries)
- Use `fsck.fat` to check/repair the test disk image
## Official Release (v0.5)

- ISO: https://echos-jkp9pw.freebuff.site/echos.iso
- SHA-256: 4e0edd8dfdb738b9e74137966a60a8f24035336f94138114c9276a5d9c511b01
- Size: 5,529,600 bytes
- Boot modes: Legacy BIOS + UEFI
