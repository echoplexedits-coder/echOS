# PHASE5_GPU_OPERATIONS — PROJECT AURORA VI Phase 5

## Actually GPU-side operations

- Present region (transfer_to_host_2d + resource_flush) — the only device-side work.

## CPU-side operations (software renderer, not GPU-accelerated)

- All composition: window blit, alpha blend, fills, text, icons.
- Damage tracking and bbox merge (gfxserver).
- Compositor output into the framebuffer.

## Distinguishability

- `gpu_active` flag in gfxserver; backend printed at startup ("GPU (VirtIO-GPU)" vs "software").
- `gpu_get_stats()` exposes present/transfer/flush counts and timings.
- GPU mode vs software mode selectable by `ECHOS_GPU=0` (no device attached).
- Benchmarks compare software-only vs GPU-present workloads.
