# GPU Driver Status — EchOS

## Backends

| Backend | Status | Notes |
|---|---|---|
| Software (VGA framebuffer) | Working (fallback) | Always available; CPU compositing. |
| VirtIO-GPU (modern transport) | Working (presentation) | Detected when `-device virtio-gpu-pci` present. CPU compositing + GPU scanout. |

## Detection

- PCI scan for vendor 0x1AF4 / device 0x1050 (VirtIO-GPU).
- Also reports any PCI class-0x03 device for inventory.
- Prints `GPU : VirtIO-GPU detected and initialized (modern transport)` or
  `GPU : no VirtIO-GPU device found` + `GPU : software fallback active`.

## VirtIO-GPU implementation

- Modern PCI transport: capability parsing (common/notify/ISR/device cfg), BAR
  mapping via `vmm_map_mmio`, device reset, feature negotiation (none requested),
  queue setup (control queue 0).
- Commands: RESOURCE_CREATE_2D, RESOURCE_ATTACH_BACKING, SET_SCANOUT,
  TRANSFER_TO_HOST_2D, RESOURCE_FLUSH (synchronous, polled completion).
- Scanout dimensions taken from the recorded framebuffer (1280x800 default).
- Backing points at the Limine framebuffer guest physical address.

## Kernel/user integration

- `SYS_GPUAVAILABLE` (65), `SYS_GPUPRESENT` (66).
- `gfxserver.c` queries availability at startup and calls `gpu_present()` after
  each composed frame when the GPU backend is active.

## Validated

- Software-only boot: `make test-gfx` 33/33, `test-gfx-stress` 42/42.
- VirtIO-GPU boot: `GPU selftest: present OK (1280x800)`, no kernel panic.
- Invalid/missing device: safe fallback, no crash.

## Limitations

- Composition still CPU-side; only scanout presentation is offloaded.
- Synchronous (polled) command completion; no interrupt-driven completion.
- No cursor queue, no 3D/virgl, no EDID handling.
- Framebuffer dimensions assumed to match scanout (1280x800).
- No tear-free/VSync claim (VirtIO-GPU has no VSync in 2D mode here).
