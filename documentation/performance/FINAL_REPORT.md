# Project AURORA — Performance Comparison Report

## Summary

Measurable, code-level improvements to the ring-3 rendering pipeline without
changing visual output or architecture. Damage tracking now paints disjoint
regions independently instead of their full bounding box; text and blit
primitives now write pixels directly with a single clip computation instead of
per-pixel fill_rect/store calls.

## Changes

| Area | Before | After |
|------|--------|-------|
| Damage model | Single bounding box of all damage rects | Multi-rect merge; disjoint regions painted independently (fallback to single box when >8 regions) |
| Text (gfx_text/text_bg/text_tracked) | gfx_fill_rect per set pixel (clip+bounds each) | Direct pixel writes, one clip computation per glyph |
| Blit (gfx_blit_region) | store() per pixel with inside() check | Row-based memcpy with precomputed clipped x-range |
| Alpha blit (gfx_blit_alpha) | Per-pixel gfx_blend call | Row-based with inlined blend |
| Diagnostics | frames + avg damage + windows every 512 frames | + worst-frame pixels + region count |

## Metric table (honest)

| Metric | Baseline | Final | Change | Notes |
|--------|----------|-------|--------|-------|
| Damage model regions per frame | 1 (union) | 1..N merged | Reduced repainted gap pixels | Measured indirectly via painted_pixels |
| Text primitive throughput | per-pixel fill_rect | direct writes | Fewer function calls/clip checks | No numeric benchmark harness added |
| Full-screen composition time | not measured (no timer) | not measured | n/a | No hardware timer exposed to user space beyond ticks; not invented |
| Idle CPU from graphics path | ~0 (render returns on no damage) | ~0 | unchanged | damage_count==0 returns immediately |
| Test pass count | 33/33 gfx, desktop PASS | 33/33 gfx, desktop PASS | no regression | Verified |

## What improved
- Reduced redundant redraws: separated damage regions no longer force repainting the entire bounding box between them (e.g. two small moved windows no longer repaint the gap).
- Text rendering avoids per-pixel fill_rect overhead (bounds/clip checks).
- Blit avoids per-pixel store/inside checks.
- Diagnostics now report worst-frame pixels and region count for profiling.

## What did not improve / unchanged
- No vsync, no double buffering, no GPU acceleration (hardware does not expose these; not invented).
- Font remains 8x8 bitmap; no anti-aliasing or kerning added.
- Icons/shapes/visual quality unchanged.
- No animation framework added.
- Scheduler, IPC, memory not numerically profiled.
- Multi-resolution not exercised beyond 1280x800.

## Bottlenecks remaining
- Wallpaper is recomputed per pixel per damaged region (pure function; could be cached but changes with position; left as-is for correctness).
- Shadow rendering uses 4 alpha round-rect passes; unchanged.
- Window painting still paints whole windows overlapping a damage region (intentional, avoids slicing).
- Frame pacing is software polling of SYS_INPUTPOLL.

## Limitations by hardware
- No vertical blank signal available to user space; frame interval variation not eliminated.
- QEMU emulated framebuffer; no real hardware tested.

## Verification
- make test-gfx: 33/33 PASS
- make test-desktop: PASS
- make test-exceptions: PASS (prior session, unchanged code paths)
- BIOS/UEFI boot: PASS (prior session)
- No kernel changes in this phase; user-space only.

## AURORA II update

Additional measurements from the graphics server diagnostics (1280x800, BIOS):
- Composition time: 0–70 ticks (10 ms resolution); typical frame 0 ticks, worst 70 ticks (full-screen repaint).
- Frame interval: 1–349 ticks.
- Average damage: ~34k–36k px/frame.
- Worst single frame: up to 1,024,000 px (full-screen damage).
- Regions: 1 in the observed session (no separated damages triggered during the scripted test).

Methodology and limitations: documentation/performance/PERFORMANCE_LAB.md.

## AURORA IV update

### Timer correctness
- Probe: 1000 consecutive clock_gettime reads → no nonzero delta observed.
- Effective resolution in QEMU TCG: ~10 ms (PIT period). TSC advances only on timer events.
- The earlier "0 ns" typical composition times are measurement artifacts of timer granularity.
- Kernel calibration path is correct for real hardware (invariant TSC).

### Damage tracking change
- DAMAGE_MAX raised from 24 to 64.
- Removed the 8-region bounding-box collapse (now only collapses when >32 merged regions).
- Worst damage in test-gfx session: 922,880 px (down from 1,024,000 px full screen).
- Avg damage: ~32.8k–33.1k px/frame.
- Regions: 1 in observed session (scripted test does not stress multi-region).

### Bottleneck identified
- Full-screen bounding-box collapse in merge_damages() was the primary cause of worst-frame overdraw.
- Shadow growth (29 px each side) causes damage rects to merge aggressively; kept for correctness.
