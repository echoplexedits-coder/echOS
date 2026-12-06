# GPU Architecture Audit — EchOS (PROJECT AURORA V, Phase 0)

## Scope

This document audits the existing EchOS graphics stack before any GPU work, per the
PROJECT AURORA V mission. No code changes are described beyond what the audit found.

## PCI enumeration and configuration-space access

- `kernel/drivers/pci.c` enumerates the PCI bus and exposes `pci_device_count()` /
  `pci_device_at()`, `pci_find_class()`, and config-space readers/writers
  (`pci_config_read8/16/32`, `pci_config_write32`).
- BAR discovery via `pci_read_bars()`; each `struct pci_device` carries up to 6 BARs
  with base, size, and I/O-vs-MMIO flag.
- MMIO apertures are mapped through `vmm_map_mmio()` (uncached window at
  `VMM_MMIO_BASE`, 512 MiB). This is reusable for GPU BAR mapping.

## Existing graphics and framebuffer initialization

- Limine provides the framebuffer; `report.fb_*` is recorded once in `kernel/main.c`
  via `gfxipc_screen_record(width, height, stride, bpp, physical, size)`.
- The kernel text console and the graphics server share the same framebuffer
  physical address (`ECHOS_SCREEN_BASE` mapping in ring 3).
- `kernel/gfx/gfxipc.c` owns screen state: owner pid, mapped bytes, physical, size.

## ACPI tables and available hardware information

- `kernel/drivers/acpi.c` parses ACPI; `acpi_init()` runs in `kernel/main.c`.
- No GPU-specific ACPI (no _DSM/OpRegion handling). ACPI is not required for the
  VirtIO-GPU path.

## Memory mapping and DMA capabilities

- VMM supports foreign/uncached MMIO mappings (`VMM_FOREIGN`, `VMM_WRITE_THROUGH`,
  `vmm_map_mmio`). Guest physical addresses are used directly as DMA buffers;
  `vmm_virt_to_phys()` converts kernel virtual to physical.
- The framebuffer's guest physical address is a valid DMA target for VirtIO devices.

## Interrupt infrastructure

- IDT/PIC/PIT at 100 Hz. IRQ 0/1/12 are preemptive switch points (AURORA VI).
- VirtIO-GPU uses MSI/legacy interrupts; the current driver polls the used ring
  synchronously and does not consume interrupts. This is acceptable for the
  synchronous present path and is documented as a limitation.

## Kernel/user-space boundaries

- Graphics server runs in ring 3 (`user/bin/gfxserver.c`); composites into the
  mapped framebuffer. Kernel exposes `SYS_SCREENINFO`, `SYS_SCREENMAP`,
  `SYS_INPUTWAIT`, etc. New `SYS_GPUAVAILABLE`/`SYS_GPUPRESENT` added for the GPU
  backend without changing the window protocol.

## Graphics server and shared-surface implementation

- `gfxserver.c` composites wallpaper, windows, frames, cursor, damage regions.
- Damage list drives partial repaint; `paint_rect` walks merged damage rects.
- Shared surfaces / SHM exist (`SYS_SHMCREATE`); not required for this phase.

## QEMU graphics-device configuration

- Default: standard VGA (bochs VBE) at 1280x800, 32 bpp. Limine exposes it as the
  framebuffer.
- VirtIO-GPU is available as `-device virtio-gpu-pci` (vendor 0x1AF4, device 0x1050).
- The first practical backend targets VirtIO-GPU modern (PCI capability) transport;
  legacy I/O transport is not offered by QEMU for GPUs.

## Existing rendering and performance benchmarks

- `make test-gfx` (33 checks), `make test-gfx-stress` (42 checks),
  `make test-latency` (46 checks), `make test-damage` (27 checks).
- GfxServer reports comp time min/last/max in ns, frame interval, damage pixels.
- Latency harness reports input-to-visible-frame in PIT ticks (1 tick = 10 ms).

## Supported graphics hardware and realistic implementation paths

1. Standard VGA / bochs VBE (software): existing, always available.
2. VirtIO-GPU (modern transport): first accelerated backend. 2D mode provides
   resource create/attach/transfer/flush/scanout; composition remains CPU-side,
   the host GPU handles scanout presentation. This is a genuine (but limited)
   accelerated path and is reported as such.
3. Other PCI display controllers: detected and reported (class 0x03) but not driven;
   safe fallback to software.

## Conclusion

Phase 0 complete. The audit identifies PCI enumeration, MMIO mapping, and the
framebuffer record as reusable foundations. VirtIO-GPU modern transport is the
realistic first accelerated backend.
