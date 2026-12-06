# GPU_RESOURCE_LIFECYCLE — PROJECT AURORA VI (Phases 3-4)

## Current implementation

- One VirtIO-GPU resource (id) created on first present; id increments on
  recreate to avoid stale references.
- Backing memory = Limine framebuffer guest physical address.
- Scanout 0 bound to the resource.
- Resource reused across all subsequent presents (transfer + flush only).
- `gpu_resource_destroy()`: sends RESOURCE_UNREF, marks invalid, increments
  destroy counter.
- `gpu_reset()`: best-effort full re-init via `gpu_init()`; if present fails
  afterward, `gpu_present_region` marks the backend unavailable (software
  fallback). Device reset does not currently restore command completion on
  this QEMU version; documented as a limitation.
- Bounds: transfer region clipped to scanout in `gpu_present_region`.
- Overflow: offset = (y*stride + x)*4 with uint64 arithmetic.
- Ownership: `resource_owner` tracks CPU/GPU; set to GPU during present,
  restored to CPU on completion.

## Async completion (Phase 4)

- Commands carry `VIRTIO_GPU_FLAG_FENCE` + unique fence_id.
- `gpu_present_async()` submits and returns a fence id.
- `gpu_wait_fence()` polls used ring with timeout; on timeout increments
  `stats.timeouts`, calls `gpu_reset()`, falls back.
- `gpu_poll_completions()` drains used ring and acknowledges ISR.
- Synchronous present remains the desktop default (correctness); async
  helpers exposed for investigation.
- Timeout handling: per-command timeout increments counter and disables backend.

## Stats

`gpu_get_stats()` exposes presents, transfers, flushes, resets, timeouts,
resource_creates, resource_destroys, and last transfer/complete ticks+ms.

## Tests

- `scripts/test-gpu.sh`: 6/6 (includes recreate after destroy on live device).
- `make test-gfx`: 33/33; `make test-gfx-stress`: 42/42 (both modes).
- Repeated present cycles (stress, 128 frames) exercise reuse path.

## Remaining

- Repeated alloc/free stress test (explicit).
- CPU/GPU ownership tokens with generation counters.
- Interrupt-driven completion (no evidence yet; polling remains).
- Device reset that actually restores command completion.
