# PHASE5_GPU_ARCHITECTURE — PROJECT AURORA VI Phase 5

## Backend interface

- `gpu_available()` — device present and initialized.
- `gpu_present_region(fb_phys, fb_bytes, x, y, w, h)` — transfer damage bbox + flush.
- `gpu_resource_destroy()` / `gpu_reset()` — resource lifecycle.
- `gpu_get_stats()` — presents, transfers, flushes, resets, timeouts, creates, destroys, timings.
- `gpu_self_test()` — present + destroy + reset + recreate.

## Separation of concerns

1. CPU software rendering: compositor in gfxserver composes into framebuffer.
2. GPU resource management: create/attach/destroy in virtio_gpu.c.
3. GPU rendering commands: none supported by device (see capabilities).
4. GPU presentation: transfer_to_host_2d + resource_flush on damage bbox.
5. Backend selection: gfxserver checks gpu_available(); falls back to software.
6. Failure recovery: timeout → available=false → software path; resource reset.

## Failure policy

- Every GPU command checks response type; on timeout sets available=false.
- Software fallback is always available; desktop continues.
- No transport-level reset (broken on this QEMU); resource-level reset only.
- No operation is reported as GPU-accelerated unless the device performed it.
