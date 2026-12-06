# GPU_OPTIMIZATION — PROJECT AURORA VI (Phases 1-4)

## Phase 1 — Investigation (aggregate)

GfxServer reports comp time (min/last/max ns) and frame interval. Kernel now
tracks per-present transfer ticks, flush ticks, complete ticks (ms) via
`gpu_get_stats()`. Per-stage split (composition vs transfer vs flush vs wait)
is partially available (transfer+flush+complete in kernel; composition in
userspace).

## Phase 2 — Damage-aware transfers

Implemented: bounding box of merged damage; idle frames skip present. See
GPU_BENCHMARKS.md.

## Phase 3 — Resource lifecycle

Implemented: destroy (RESOURCE_UNREF), recreate with new id, bounds clipping,
overflow-safe offset, ownership tracking, stats. See
GPU_RESOURCE_LIFECYCLE.md.

## Phase 4 — Async completion

Implemented: fence tracking, `gpu_wait_fence` with timeout + reset fallback,
`gpu_poll_completions` (ISR acknowledge + used-ring drain). Synchronous present
remains default for correctness. Timeout disables backend (software fallback).

## Measured result

GPU mode remains slower than software in the stress workload (see
GPU_BENCHMARKS.md). Reported honestly as a regression.
