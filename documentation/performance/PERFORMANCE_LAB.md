# EchOS Performance Lab (Project AURORA II)

## Timing source
- Kernel PIT at 100 Hz (`ECHOS_TIMER_HZ = 100`), exposed to user space via `getticks()`.
- Resolution: 1 tick = 10 ms. Composition times shorter than one tick quantize to 0 ticks; the worst observed frame is reported separately.
- No hardware vsync or framebuffer page-flip is available; frame interval = time between consecutive `render()` calls that produced output.

## Timer resolution (measured, AURORA IV)

Probe: 1000 consecutive `clock_gettime(ECHOS_CLOCK_MONOTONIC)` reads in the
graphics server at startup.

Result: **no nonzero delta observed in 1000 consecutive reads.**

Conclusion: `clock_gettime` returns values expressed in nanoseconds, but the
effective resolution in this QEMU TCG environment is the PIT period (~10 ms).
The TSC advances only on timer events, not per instruction. Therefore:
- The earlier "0 ns" typical composition times are **measurement artifacts**
  of timer granularity, not evidence of sub-millisecond composition.
- The 430 ms worst frame is real (multiple timer ticks).
- Nanosecond values must be interpreted with ~10 ms precision; report
  composition times in milliseconds or ticks for honesty.

On real hardware with an invariant TSC, resolution would be genuinely
nanosecond-scale; the kernel's calibration path is correct for that case.

## Server diagnostics
`GFXSERVER.ELF` prints every `STATS_FRAMES` (128) rendered frames:
`frames, avg damage px, worst px, regions, windows | comp min/last/max ticks, interval min/last/max ticks`

- `avg damage`: cumulative repainted pixels / frames.
- `worst`: worst single-frame repainted pixels.
- `regions`: merged damage regions in the last frame.
- `comp`: composition time (render() wall time) in ticks, min/last/max.
- `interval`: time between rendered frames in ticks, min/last/max.

## Reproducible test procedure
1. `make test-gfx` (BIOS, entry 7) drives the desktop through QEMU monitor.
2. Serial log `build/serial-gfx.log` contains the diagnostic lines.
3. Extract with: `grep "avg damage" build/serial-gfx.log`.

## Observed (AURORA II session, 1280x800)
- 128 frames: avg damage 36412 px, worst 801131 px, regions 1, windows 5.
- 256 frames: avg damage 34277 px, worst 1024000 px, regions 1, windows 6.
- Composition: min 0 ticks, max 70 ticks (700 ms worst case, likely full-screen repaint).
- Frame interval: min 1 tick, max 349 ticks.

## Limitations
- 10 ms timer resolution; sub-tick composition times report as 0.
- No per-process CPU accounting in user space; graphics server CPU time not separately measured.
- Memory consumption measured via PMM free-frame count at boot, not per-frame.
- No vsync; frame interval variation includes idle waits (`sleep_ms(2)`).
- UEFI graphical session not exercised (environment time limit).

## Test matrix (planned)
- Full-screen: open launcher + Control Centre simultaneously.
- Partial: single window move.
- Text-heavy: Terminal sustained output.
- Alpha-heavy: Control Centre glass.
- Overlapping: 4+ windows.
- Rapid movement: drag window.
- Dock animations: hover.
- Control Centre updates.
- Multi-app: Files + Settings + Monitor.
- Idle: no input for 30s (no frames expected).
