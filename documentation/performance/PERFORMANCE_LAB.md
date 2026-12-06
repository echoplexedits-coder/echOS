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

## Input-to-frame latency (AURORA IV+)

What is measured: when `input_poll()` returns an event, the graphics server
stamps it with the current PIT tick *before* the handler runs. Only an event
that changes the damage list is queued (an event that paints nothing has no
first frame to attribute to; those are counted separately). At the end of
`render()`, after the cursor is drawn, every queued stamp is attributed to
that frame: latency = frame-completion tick - receipt tick. This covers the
server's handling and composition, not the path from the physical device to
the guest's input queue.

Time base: whole 100 Hz PIT ticks (1 tick = 10 ms). In QEMU TCG the clock
advances only when a timer interrupt fires, so a reported 0 means "painted in
the same tick" (under 10 ms); it is not a finer measurement. Percentiles at or
above the top histogram bucket print as `15+`. The server prints this caveat
with every report.

Commands:
- `make test-gfx` — plain desktop session; input-latency lines in
  `build/serial-gfx.log`.
- `make measure-latency` — boot with `echos.stress=1` (the stress client in
  normal, animating mode) and inject mouse moves for up to 60 s; lines in
  `build/serial-latency.log`.

Measured 2026-12-06, BIOS, QEMU TCG, 1280x800. Timing under TCG depends on
host CPU contention, so the stress session was run twice and both samples are
reported rather than pretending one is the distribution.

| Session | Events | Histogram (ticks) | Avg | p50 | p95 | Max |
| --- | --- | --- | --- | --- | --- | --- |
| Desktop (`test-gfx`) | 488 | 0:303, 1:8, 2:9, 3:4, 4:2, 5:17, 6:1, 7:7, 8:11, 9:5, 10+:121 | 8.7 (87 ms) | 0 | 15+ (≥150 ms) | 69 (690 ms) |
| Stress run A (`measure-latency`) | 98 | 7:3, 8:4, 9:6, 10+:85 | 11.5 (115 ms) | 12 (120 ms) | 14 (140 ms) | 24 (240 ms) |
| Stress run B (`measure-latency`) | 101 | 10+:101 | 23.1 (231 ms) | 15+ (≥150 ms) | 15+ (≥150 ms) | 77 (770 ms) |

The desktop session is bimodal: 62% of events painted within the same tick
(cursor-only or small damage), while opening the launcher, menus, Control
Centre and Settings repaints large areas and produces the ≥150 ms tail. Under
the animating stress client every event waits for a frame that is already
repainting four windows, so no event completed in the same tick in either
run; the two runs differ by a factor of about two (115 ms vs 231 ms average)
because the host was more contended during run B. Latency follows the cost of
the frame that carries the effect, not the number of events. These are TCG
timings on one machine, not hardware timings, and the sample is one session
per row.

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
