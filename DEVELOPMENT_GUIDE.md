# EchOS Development Guide

## Build System

```sh
make kernel      # Compile and link the kernel
make user        # Build native user programs
make iso         # Build BIOS+UEFI ISO
make testdisk    # Build 64 MiB FAT32 test disk
make test        # Run boot tests
make clean       # Remove build output
```

## Toolchain

- GCC 13.3.0 (freestanding mode)
- Limine 12.11.2 bootloader
- xorriso for ISO creation
- QEMU for testing

## Architecture

- x86_64 freestanding kernel
- Ring-3 user processes
- 4-level paging with copy-on-write
- Preemptive round-robin scheduler
- FAT32 filesystem (writable)
- AHCI storage driver
- VirtIO-net network driver (experimental)

## Adding New Programs

1. Create `user/bin/myprogram.c`
2. Add to `scripts/build-user.sh` sources list
3. Rebuild with `make user`

## Adding New Syscalls

1. Add number to `include/echos/syscall_numbers.h`
2. Add handler in `kernel/syscall/syscall.c`
3. Add dispatch case
4. Update `include/echos/abi.h` if needed

## Testing

- `make test` - BIOS + UEFI boot tests
- `scripts/test-signals.sh` - Signal tests
- `scripts/test-jobs.sh` - Job control tests
- `scripts/test-storage.sh` - Storage tests (requires QEMU)
- `scripts/test-persist.sh` - Persistence tests (requires QEMU)
