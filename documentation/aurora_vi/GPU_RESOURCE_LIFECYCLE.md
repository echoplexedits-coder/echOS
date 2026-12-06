# GPU_RESOURCE_LIFECYCLE — PROJECT AURORA VI (Phases 3-4)

## Current implementation

- One VirtIO-GPU resource (id) created on first present; id increments on
  recreate to avoid stale references.
- Backing memory = Limine framebuffer guest physical address.
- Scanout 0 bound to the resource.
- Resource reused across all subsequent presents (transfer + flush only).
- `gpu_resource_destroy()`: sends RESOURCE_UNREF, marks invalid, increments
  destroy counter.
- `gpu_reset()`: resource-level reset (destroy + recreate on the live device).
  Transport-level device reset is deliberately NOT performed: on this QEMU
  version it leaves the virtqueue unable to complete commands. Resource
  recreation keeps present working; transport failures still disable the
  backend (software fallback).
- Bounds: transfer region clipped to scanout in `gpu_present_region`.
- Overflow: offset = (y*stride + x)*4 with uint64 arithmetic.
- Ownership: `resource_owner` tracks CPU/GPU; set to GPU during present,
  restored to CPU on completion.

## Async completion (Phase 4)

Removed: async helpers were synchronous wrappers with fence tracking only;
not truly non-blocking. Synchronous present with per-command timeout and
reset fallback remains the implementation. Timeout handling: per-command
 timeout increments counter and disables backend (software fallback).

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
