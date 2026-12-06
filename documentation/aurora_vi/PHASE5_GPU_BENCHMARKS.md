# PHASE5_GPU_BENCHMARKS — PROJECT AURORA VI Phase 5

## Workload: identical stress workload, GPU-present vs software-only

See GPU_BENCHMARKS.md (Aurora V/VI) for the full numbers. Summary:

- Software composition median ~50 ms / max ~620 ms.
- GPU damage-aware present median ~100 ms / max ~670 ms.
- GPU mode is SLOWER in this workload (transfer overhead dominates).
- Reported honestly as a regression; no fabricated speedup.

## Why GPU is slower here

The device only accelerates the final transfer/present; composition remains CPU.
Transfer overhead (command round-trips + flush) exceeds the software present cost
for this framebuffer size. A larger benefit would require native 2D commands,
which the device does not provide.
