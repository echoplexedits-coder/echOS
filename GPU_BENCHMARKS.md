# GPU Benchmarks — EchOS (PROJECT AURORA V)

Workload: `scripts/test-gfx-stress.sh` (4 animated windows + desktop, 128 frames),
BIOS, 1280x800, 100 Hz PIT. Each mode ran the full stress session successfully
(42/42 checks).

## Method

- Software mode: `scripts/test-gfx-stress.sh` (no GPU device).
- GPU mode: `ECHOS_GPU=1 scripts/test-gfx-stress.sh` (VirtIO-GPU present; CPU
  compositing + per-frame transfer/flush/scanout).
- Numbers are the GfxServer's own report lines (min/last/max in nanoseconds;
  interval in nanoseconds; input latency in PIT ticks, 1 tick = 10 ms).

## Composition time (ns)

| Metric | Software | VirtIO-GPU | Delta |
|---|---|---|---|
| comp min  | 20,000,000 | 30,000,000 | +10,000,000 |
| comp last (final frame) | 30,000,000 | 80,000,000 | +50,000,000 |
| comp max  | 280,000,000 | 670,000,000 | +390,000,000 |

## Frame interval (ns)

| Metric | Software | VirtIO-GPU |
|---|---|---|
| interval min  | 40,000,000 | 40,000,000 |
| interval last | 50,000,000 | 90,000,000 |
| interval max  | 4,540,000,000 | 4,190,000,000 |

## Damage

| Metric | Software | VirtIO-GPU |
|---|---|---|
| frames | 128 | 128 |
| avg damage (px) | 126,727 | 117,829 |
| worst damage (px) | 899,691 | 1,024,000 |

## Input-to-visible-frame latency (PIT ticks, 1 tick = 10 ms)

| Metric | Software | VirtIO-GPU |
|---|---|---|
| events | 262 | 293 |
| min  | 0 | 0 |
| avg  | 2.2 | 4.9 |
| p50  | 2 | 6 |
| p95  | 5 | 10 |
| p99  | 10 | 15 |
| max  | 14 | 17 |

## Damage-aware update (PROJECT AURORA VI, Phase 2)

After Phase 2, `gpu_present` transfers only the bounding box of the merged damage
region (full frame only when damage covers the screen or escapes bounds). Idle
frames (damage.count == 0) skip the present entirely.

In the stress workload the merged damage is effectively full-screen (worst
~1.0 M px of 1.024 M), so transfer size is unchanged and composition stays
~100 ms median in GPU mode vs ~50 ms in software. The win is on idle frames,
which now do zero GPU work. Further wins require region clipping of multi-rect
transfers and removing synchronous polling (Phases 3-4).

## Honest assessment

- The VirtIO-GPU path is **slower** in this implementation: composition median rose
  from ~30 ms to ~80 ms and input latency roughly doubled. The cause is the
  synchronous per-frame `TRANSFER_TO_HOST_2D` + `RESOURCE_FLUSH` of the whole
  1280x800 framebuffer over a polled virtqueue, which blocks the compositor.
- The host scanout itself is genuine (the device accepts the resource and flushes),
  but no rendering work moved off the CPU; composition stays CPU-side.
- This is reported as a regression, not a speedup, per the mission rules.

## Next steps to improve

- Transfer only damaged regions instead of the full framebuffer each frame.
- Batch/defer flushes; use the cursor queue for pointer updates.
- Move to interrupt-driven completion instead of polled waits.
- Only then re-measure and claim improvement.
