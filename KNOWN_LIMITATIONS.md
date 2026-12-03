# EchOS Known Limitations

## Not Implemented

- USB subsystem (xHCI, HID, mass storage)
- Package manager (echopkg is a stub)
- GPU acceleration, page flipping, vsync and a separate render thread
- A window protocol between a ring 3 program and the compositor: an
  application cannot open a window or receive input events yet
- Window resize handles, snapping, tiling, per-window cursors, window menus
- Desktop notifications, clipboard, lock screen, user sessions, HiDPI
  scaling, multiple displays and screen blanking (DPMS)
- Installer
- Recovery environment
- User authentication (login)
- File permissions / ownership enforcement
- SMP / multi-core
- POSIX libc
- Physical hardware testing
- Secure Boot
- TCP listener (the client side exists: handshake, data, close, RST)
- TCP window scaling, congestion control or retransmission timers
- IPv6, fragmentation and reassembly
- HTTP client
- NVMe driver
- Audio driver
- Power management

## Partially Implemented

- Networking (VirtIO-net legacy driver, ARP with cache/pending queue and
  timeout, DHCP client, DNS lookups and a minimal TCP client). VERIFIED against
  a real emulated device: see the `NETTEST` report in NETWORKING_GUIDE.md. The
  modern VirtIO device (1AF4:1041) is reported but not driven.
- Graphics (Milestone 19): surfaces with a clipping invariant, rasterisers,
  alpha blending, bitmap text, a window manager (z-order, focus,
  decorations, damage, partial presentation) and a desktop shell with a
  panel, launcher, three applications and a save-under cursor. TESTED in
  QEMU BIOS: 72 boot checks plus `make test-desktop`, which injects real
  PS/2 input and compares real 1280x800 screendumps. The applications are
  kernel functions drawing into client surfaces, not separate processes;
  composition is software only. See documentation/GRAPHICS_DESKTOP.md.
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
- Network device path: DHCP lease, gateway ARP, ICMP echo, UDP echo, DNS A
  record and a TCP handshake/data/close all verified under QEMU
- Network tools: ip, netstat, ping, nslookup and udptest verified from
  the interactive shell
- Desktop composition, launcher, z-order, focus and cursor: verified from
  real QEMU screendumps with injected mouse and keyboard events (BIOS)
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
- No network in the standard boot test; `scripts/test-network.sh` and
  `scripts/test-net-tools.sh` attach a NIC explicitly with `ECHOS_NET=1`
- The UEFI boot test with a NIC attached did not finish inside this
  environment's 300 s command limit, so only its earlier no-NIC run is verified
