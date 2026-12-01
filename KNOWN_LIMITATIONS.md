# EchOS Known Limitations

## Not Implemented

- USB subsystem (xHCI, HID, mass storage)
- Desktop environment / window manager
- Package manager (echopkg is a stub)
- Installer
- Recovery environment
- User authentication (login)
- File permissions / ownership enforcement
- SMP / multi-core
- POSIX libc
- Physical hardware testing
- Secure Boot
- DHCP client
- DNS resolver
- TCP connection management
- HTTP client
- NVMe driver
- Audio driver
- Power management

## Partially Implemented

- Networking (VirtIO-net driver + basic stack, unverified)
- Graphics (primitives only, no windowing)
- User management (basic, no enforcement)
- GPT partition parsing (not integrated with block layer)
- PCI BAR discovery (implemented, not all drivers use it)

## Verified

- BIOS boot: 219/219 checks PASS
- UEFI boot: 219/219 checks PASS
- Signal tests: 9/9 PASS
- Storage persistence: scripted, UNVERIFIED in this environment
- PCI enumeration: 6 devices found
- ACPI: RSDP, RSDT/XSDT, MADT, MCFG parsed
- AHCI: LBA28/LBA48, read/write
- FAT32: create, read, write, append, truncate, delete
- Process management: fork, exec, wait, pipes
- Scheduler: preemptive round-robin, priorities
- Signals, TTY, job control

## Environment Limitations

- QEMU only (no physical hardware)
- Single CPU
- 512 MiB RAM tested
- No network in standard test configuration
