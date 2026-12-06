# GPU Architecture — EchOS

## Overview

EchOS keeps all rendering in the ring-3 graphics server (`user/bin/gfxserver.c`)
and the custom kernel's software framebuffer compositor. A GPU backend is an
optional presentation accelerator, selected at runtime, with a guaranteed
software fallback.

## Components

- `kernel/drivers/virtio_gpu.c`: VirtIO-GPU modern-transport driver (detection,
  init, queue, 2D commands, present).
- `kernel/gfx/gfxipc.c`: screen record + `gfxipc_gpu_available/present` helpers.
- `kernel/syscall/syscall.c`: `SYS_GPUAVAILABLE` (65), `SYS_GPUPRESENT` (66).
- `user/bin/gfxserver.c`: queries availability, calls `gpu_present()` per frame.

## Data flow

1. Limine framebuffer physical address is recorded (`gfxipc_screen_record`).
2. `gpu_init()` runs after screen record; if VirtIO-GPU present, creates a 2D
   resource backed by the framebuffer physical, binds scanout 0.
3. gfxserver composites into the mapped framebuffer (CPU).
4. After each frame, if GPU active, `gpu_present()` issues
   `TRANSFER_TO_HOST_2D` + `RESOURCE_FLUSH` over the control queue.

## Backend selection

- `gpu_available()` true and init succeeded: use GPU present path.
- Otherwise: software only (framebuffer is directly visible).

## Fallback

- Missing/invalid device or init failure: `gpu_init()` returns false, kernel and
  gfxserver stay on software. No crash.
- Runtime present failure returns `-EIO`; gfxserver ignores (frame already in
  framebuffer for software, but in GPU mode a failed present means stale scanout).

## Limitations

See `GPU_DRIVER_STATUS.md`.
