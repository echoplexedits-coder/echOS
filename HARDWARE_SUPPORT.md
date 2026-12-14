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
- Linear framebuffer (32-bit RGB, via Limine), 1280x800 tested
- 8x8 bitmap font at 2x scale (16x16 cells) for the boot console, at an
  integer scale for the desktop
- Drawing primitives (rect, alpha rect, gradients, outline, rounded rect,
  line, disc, blit, text) checked against off-screen buffers at boot
- Ring 3 graphics server: composition, windows with a title bar, border,
  buttons and an alpha shadow, z-order, focus, damage and partial present
- Desktop shell: wallpaper, a panel with a start button, taskbar buttons, a
  network indicator and the PIT uptime, a launcher and a save-under cursor
- Software cursor with save-under (moves without leaving a trail)
- Serial console (COM1, 16550 UART)

### Networking
- Legacy VirtIO-net (1AF4:1000) and Intel E1000 (8086:100e, 8086:100f)
- Ethernet, ARP, IPv4, ICMP echo, UDP, DHCP and DNS A lookups
- A single outbound TCP stream with HTTP and TLS 1.2 in user space
- QEMU verification with `scripts/test-network.sh` and `make test-web`.
  The VMware configuration uses the 82545EM model with NAT. VMware
  Workstation and physical cards have not been tested.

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
- Modern VirtIO-net (0x1041, registers behind PCI capabilities) — recognised
  and reported, NOT driven
- Wi-Fi, E1000e and VMXNET3 — NOT IMPLEMENTED
- TCP listener and a general socket API — NOT IMPLEMENTED
- 3D acceleration, vsync and page flipping. The optional VirtIO-GPU backend
  presents surfaces composed in software.
- Multiple displays, HiDPI scaling, DPMS — NOT IMPLEMENTED
- Audio — NOT IMPLEMENTED
- SMP (multi-core) — NOT IMPLEMENTED
- 5-level paging — NOT IMPLEMENTED
- ACPI power management — NOT IMPLEMENTED
- Secure Boot — NOT SUPPORTED

## Physical Hardware

**No physical hardware has been tested.** All verification was done in QEMU.
Hardware compatibility is not claimed for real machines.