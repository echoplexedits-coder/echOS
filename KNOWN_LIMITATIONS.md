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

- Networking (VirtIO-net legacy driver, ARP with cache/pending queue,
  DHCP client, DNS query encoder; the framing/parsing paths are self-tested
  at boot but no run has attached a NIC, so the device path is UNVERIFIED)
- Graphics (rect/line/circle/blit checked off-screen at boot; no windowing)
- User management (salted password hashes and permission checks self-tested;
  no file system enforces them yet)
- GPT partition parsing (self-tested on a synthetic disk; no partition
  device is created and no real GPT disk has been read)
- PCI BAR discovery (implemented and used by the VirtIO-net driver)

## Verified

- BIOS boot: all checks PASS
- UEFI boot: all checks PASS
- Boot self-tests: console geometry, user hashes/permissions, GPT CRC/
  parsing, network checksums/ARP/DHCP/DNS all pass in the boot log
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
