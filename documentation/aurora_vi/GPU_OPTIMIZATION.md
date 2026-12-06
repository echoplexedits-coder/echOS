# GPU_OPTIMIZATION — PROJECT AURORA VI

## Status: Phase 2 complete; Phases 3-5 in progress

- Phase 1: Instrumentation of composition/transfer/flush/completion not yet
  split into separate timers; GfxServer reports aggregate comp time only.
- Phase 2: Damage-aware transfers implemented (bounding box of merged damage;
  idle frames skip present). See GPU_BENCHMARKS.md.
- Phase 3: Resource lifecycle hardening (reuse, bounds, reset recovery) partially:
  single resource reused; no explicit destroy/recreate test yet.
- Phase 4: Async completion not yet implemented; polling remains.
- Phase 5: No GPU-side 2D ops beyond transfer/flush/scanout; composition CPU.

## Measured result

GPU mode remains slower than software in the stress workload (see
GPU_BENCHMARKS.md). Reported honestly as a regression.
