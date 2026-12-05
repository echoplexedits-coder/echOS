# Project AURORA III — Phase Zero Audit

Commit audited: 3fb15c0 (plus local timing changes in progress).

## Existing functionality
- Ring-3 graphics server (GFXSERVER.ELF) + desktop shell (DESKTOP.ELF).
- Shared surfaces via SYS_SHMCREATE, message queues (32 entries, 1000-byte data), screen mapping (VMM_FOREIGN), drained PS/2 input.
- Compositor: wallpaper + windows in z-order, rounded frames, shadows, title bars, clipped partial redraw, save-under cursor.
- Damage tracking: multi-rect (DAMAGE_MAX=24), merge overlapping, fallback to single box when >8 regions.
- Primitives: fill rect, alpha blend, gradient, rounded rect, disc, line, blit, text (8x8 bitmap, direct pixel writes).

## Existing optimisations (AURORA I/II)
- Direct-pixel text (gfx_text/text_bg/text_tracked).
- Row-based blit/alpha blit.
- Multi-rect damage merge.
- Composition + frame-interval timing (now nanosecond via clock_gettime/TSC).

## Actual implementation gaps
- Occlusion engine: not implemented. All windows overlapping a damage rect are painted in full, including fully obscured regions. Transparency makes naive occlusion unsafe.
- Font: 8x8 bitmap only, no anti-aliasing, no kerning, no glyph cache.
- Animation framework: none.
- Multi-window stress app: none.
- Double buffering: not available (single framebuffer mapping; no page flip).
- Hardware vsync: not available (no VBLANK to user space).
- Per-process CPU accounting: not exposed to user space.
- Resolution scaling: only 1280x800 exercised by automated tests.

## Known defects
- None causing test failures. test-gfx 33/33, test-desktop PASS, BIOS boot PASS.

## Unverified claims
- UEFI graphical session not fully exercised (environment time limit; kernel reaches idle only).
- No numeric per-application CPU/memory profiling.
- No measurement of input-to-response latency (methodology documented, not instrumented).

## Test infrastructure limitations
- PIT/TSC timing available via clock_gettime (nanosecond, TSC-based when invariant TSC present).
- QEMU monitor drives input; screendumps provide pixel verification.
- UEFI boot test exceeds 300s command limit in this environment.

## Timer source
- Invariant TSC calibrated at boot (clock_init). clock_gettime(ECHOS_CLOCK_MONOTONIC) returns nanoseconds. Fallback to PIT ticks (10 ms) if TSC unavailable.
EOF
echo done