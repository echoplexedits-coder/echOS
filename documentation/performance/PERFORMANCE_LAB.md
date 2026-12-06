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

## Input latency (AURORA IV+, two stages)

Every input event carries three stamps:

- **arrival** — the PS/2 driver stamps `echos_input_event.tick` with the PIT
  tick as the IRQ decodes the byte/packet. This is the earliest moment the
  guest knows about the event.
- **receipt** — the graphics server reads the PIT again when `input_poll()`
  hands it the event, before the handler runs.
- **paint** — the end of the first `render()` that painted the event's damage,
  after the cursor is drawn.

Two waits are derived and reported separately:

- **queue wait** = receipt − arrival, recorded for *every* event. It covers the
  kernel input queue plus whatever kept the server from polling: exactly the
  part the old single metric silently skipped.
- **latency to paint** = paint − receipt, recorded only for an event that
  changed the damage list. An event that paints nothing has no first frame and
  is counted separately as "without a repaint".

Time base: whole 100 Hz PIT ticks (1 tick = 10 ms). In QEMU TCG the clock
advances only on timer interrupts, so a 0 means "within the same tick" (under
10 ms), not a finer measurement. The histograms keep one bucket per tick from
0 to 99 (0–990 ms) so a percentile reports a real tick count; only 100 or more
collapses into one bucket, which prints as `100+`. The exact maximum is printed
separately, so even a `100+` percentile sits next to a precise max. The server
prints this caveat with every report.

Commands:
- `make test-gfx` — plain desktop session; latency lines in
  `build/serial-gfx.log`.
- `make measure-latency` — boot with `echos.stress=1` (the stress client in
  normal, animating mode) and inject mouse moves for up to 60 s; lines in
  `build/serial-latency.log`.

Measured 2026-12-06, BIOS, QEMU TCG, 1280x800, one session per row.

| Session | Wait | Events | Histogram (ticks) | Avg | p50 | p95 | p99 | Max |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Desktop (`test-gfx`) | queue wait | 514 | 0:30, 1:332, 2:8, 3:4, 4:9, 5:8, 6:4, 7:3, 8:3, 9:8, 10:7, 11:7, 12:2, 13:2, 14:2, 15:4, 16:1, 17:2, 18:1, 19:2, 20:2, 21:4, 22:3, 23:1, 24:3, 25:3, 26:5, 27:4, 28:1, 29:3, 30:2, 31:1, 32:8, 33:2, 34:4, 36:1, 37:4, 38:2, 39:2, 40:2, 41:2, 43:1, 44:1, 45:1, 48:1, 51:1, 53:1, 56:1, 58:1, 61:1, 66:5, 71:1, 76:1 | 7.1 (71 ms) | 1 | 37 (370 ms) | 66 (660 ms) | 76 (760 ms) |
| Desktop (`test-gfx`) | latency to paint | 469 | 0:287, 1:29, 2:1, 3:2, 4:5, 6:5, 7:2, 8:17, 9:6, 10:11, 11:8, 12:2, 13:1, 14:4, 15:1, 18:2, 32:6, 39:9, 41:4, 42:1, 43:15, 44:1, 45:7, 58:13, 61:13, 74:1, 75:4, 76:12 | 11.1 (111 ms) | 0 | 61 (610 ms) | 76 (760 ms) | 76 (760 ms) |
| Stress (`measure-latency`) | queue wait | 99 | 0:4, 1:10, 2:19, 3:14, 4:12, 5:19, 6:10, 7:7, 8:1, 10:1, 13:1, 15:1 | 3.9 (39 ms) | 4 | 7 (70 ms) | 15 (150 ms) | 15 (150 ms) |
| Stress (`measure-latency`) | latency to paint | 99 | 4:1, 5:53, 6:39, 7:3, 17:3 | 5.8 (58 ms) | 5 | 7 (70 ms) | 17 (170 ms) | 17 (170 ms) |

Widening the histogram is what made these numbers mean anything: the old
0–14 + `15+` version reported the desktop's p95 as `15+` when it was really 61
ticks (610 ms), and the stress session's p99 likewise. The two stages also
split cleanly. On the desktop 61% of paint latency is a same-tick repaint
(cursor-only or small damage), while queue wait is 1 tick for two thirds of
events — the server is normally already polling when the event arrives. The
tail comes from the sessions' big repaints: opening the launcher, menus,
Control Centre and Settings, and in the queue in the same moments, when the
server takes tens of ticks to come back to `input_poll()`. Under the animating
stress client the server is never idle, so queue wait stays inside 15 ticks and
is mostly 0–7, and every event waits for a frame that is already repainting four
windows — paint latency clusters at 5–7 ticks, with a 17 tick group that appears
in every partial report of that run, i.e. roughly two stress refresh periods. Latency follows the cost of the frame that
carries the effect, not the number of events. A previous stress run measured
115–231 ms averages with the host more contended, so treat the absolute
numbers as TCG, one-machine figures; the shape (bimodal desktop, tight stress
cluster) is what repeats.

Unpainted events: 45 in the desktop session (focus/keys that changed nothing
visible), 0 in the stress session. They contribute to queue wait but not to
paint latency.

## Observed (AURORA II session, 1280x800)
- 128 frames: avg damage 36412 px, worst 801131 px, regions 1, windows 5.
- 256 frames: avg damage 34277 px, worst 1024000 px, regions 1, windows 6.
- Composition: min 0 ticks, max 70 ticks (700 ms worst case, likely full-screen repaint).
- Frame interval: min 1 tick, max 349 ticks.

## Limitations
- 10 ms timer resolution; sub-tick composition and queue waits report as 0.
- Queue wait starts at the driver's decode of a byte/packet, not at the
  physical device: the PS/2 controller latency is outside the guest and
  therefore outside this measurement.
- Paint latency is stamped at the end of `render()`; the time the display
  takes to show that framebuffer is not measurable inside QEMU without a
  capture, so it is excluded rather than guessed.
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
