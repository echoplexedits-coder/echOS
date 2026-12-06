# PERFORMANCE_RESULTS — PROJECT AURORA VI

See `GPU_BENCHMARKS.md` for the GPU vs software comparison. Summary:

Stress workload (4 animated windows, 128 frames, 1280x800):

| Metric | Software | VirtIO-GPU (damage-aware) |
|---|---|---|
| comp median (ns) | 50,000,000 | 100,000,000 |
| comp max (ns) | 620,000,000 | 670,000,000 |
| input latency avg (ticks) | ~2.2 (pre) | ~5.6-6.8 |

GPU mode is slower in this workload due to synchronous full-frame-class
transfers and polled completion. Reported honestly as a regression.
