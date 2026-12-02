# EchOS Hardware Support

## Tested Platforms

- QEMU 8.2.2 (SeaBIOS) — PASS
- QEMU 8.2.2 (OVMF 2024.02) — PASS

## Supported Hardware

### Boot
- Legacy BIOS (SeaBIOS, and compatible)
- UEFI (OVMF, and compatible)
- Limine bootloader (hybrid BIOS/UEFI ISO)

### CPU
- x86_64 (AMD64/Intel 64)
- Single CPU only (no SMP)
- 4-level paging only (5-level not supported)

### Memory
- Up to 64 GiB physical address space (frame bitmap limit)
- Minimum: 512 MiB recommended

### Storage
- AHCI SATA controllers
- ATA/IDE (via AHCI emulation)
- FAT32 filesystem (read/write)
- GPT partition tables (read only; no partition device is created yet)

### Input
- PS/2 keyboard (scancode set 1, US layout)
- PS/2 mouse (3/4-byte packets, wheel)

### Display
- Linear framebuffer (32-bit RGB, via Limine)
- 8x8 bitmap font at 2x scale (16x16 cells)
- Drawing primitives (rect, line, circle, blit) checked against an
  off-screen buffer at boot
- Software cursor with save-under (moves without leaving a trail)
- Serial console (COM1, 16550 UART)

### Networking
- VirtIO-net PCI devices, legacy I/O interface (0x1000) only
- Ethernet, ARP (cache and pending queue), IPv4, ICMP echo, UDP
- DHCP client and DNS query encoder (no live lease or lookup has been
  verified: no QEMU run has attached a NIC yet)
- The checksum, address, ARP, DHCP and DNS code is exercised by a boot
  self-test; the device path itself is UNVERIFIED

### Timers
- PIT (Programmable Interval Timer) at 100 Hz
- Local APIC (virtual wire mode)

### PCI
- PCI configuration mechanism #1
- Device enumeration (all buses, slots, functions)

### ACPI
- RSDP/RSDT/XSDT discovery
- MADT parsing (CPU count, I/O APIC)
- MCFG (ECAM base, not yet used by a driver)

## Unsupported Hardware

- USB (xHCI, USB keyboard/mouse) — NOT IMPLEMENTED
- NVMe — NOT IMPLEMENTED
- Modern VirtIO-net (0x1041, PCI capabilities) — NOT IMPLEMENTED
- WiFi, physical Ethernet MAC drivers — NOT IMPLEMENTED
- TCP connection management, HTTP and sockets — NOT IMPLEMENTED
- Audio — NOT IMPLEMENTED
- SMP (multi-core) — NOT IMPLEMENTED
- 5-level paging — NOT IMPLEMENTED
- ACPI power management — NOT IMPLEMENTED
- Secure Boot — NOT SUPPORTED

## Physical Hardware

**No physical hardware has been tested.** All verification was done in QEMU.
Hardware compatibility is not claimed for real machines.