# INITIAL_AUDIT — PROJECT AURORA VI (Phase 0)

## Rendering architecture (actual)

- Kernel: Limine framebuffer recorded via `gfxipc_screen_record`; graphics
  server (ring 3) maps it at `ECHOS_SCREEN_BASE`.
- `user/bin/gfxserver.c` composites wallpaper, windows, frames, cursor, damage.
- Damage list (`user/lib/damage.c`) tracks dirty rects; `merge_damages` merges
  into `merged[]`; each `paint_rect` repaints one merged region.
- GPU backend (`kernel/drivers/virtio_gpu.c`): VirtIO-GPU modern transport,
  control queue, 2D resource backed by framebuffer physical, scanout 0.
- Present path: `gpu_present_region` → TRANSFER_TO_HOST_2D + RESOURCE_FLUSH.

## GPU transfer behavior (actual, before Phase 2)

- Full-frame transfer every present (whole 1280x800).
- Synchronous polled completion.
- Resource created once; backing = framebuffer physical.

## After Phase 2

- Transfer region = bounding box of merged damage; full frame only when damage
  covers screen or escapes bounds.
- Idle frames (damage.count == 0) skip present entirely.
- Region clipping to scanout.

## Font rasterization

- Single bitmap font stretched to all sizes (no TrueType). Identified as the
  main visual gap; Phase 6 (typography) not yet implemented.

## UI design tokens

- Hard-coded colors/sizes in gfxserver.c; no shared token file yet.
  Phase 7 not yet implemented.

## Bottlenecks

1. Synchronous full-frame transfer (addressed partially by Phase 2).
2. CPU-side composition (unchanged; VirtIO-GPU 2D has no fill/blit offload here).
3. Polled completion waits.
4. Text rendering (bitmap font).

## Remaining work

Phases 3-14: resource lifecycle hardening, async completion, real GPU 2D ops,
typography (TrueType), design system, icons, app redesign, frame pacing,
stress, honest perf comparison, visual QA, regression/release.
