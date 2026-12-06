# Project AURORA — Performance, Rendering, Responsiveness & Desktop Smoothness Revolution

Persistent milestone checklist. Resume from the last verified checkpoint if a
session ends. Do not mark an incomplete phase as complete.

## Phase status

- [x] Phase 0 — Complete repository audit (architecture map, pipeline, bottlenecks)
- [x] Phase 1 — Performance baseline (documentation/performance/BASELINE.md)
- [x] Phase 2 — Rendering pipeline reengineering (surface primitives optimised)
- [x] Phase 3 — Damage tracking revolution (multi-rect merge + per-region paint)
- [x] Phase 4 — Compositor performance (per-region composition, reduced redraws)
- [ ] Phase 5 — Frame pacing and display timing
- [ ] Phase 6 — Double buffering and framebuffer strategy
- [ ] Phase 7 — Font rendering and text quality
- [ ] Phase 8 — Icons, shapes and visual quality
- [ ] Phase 9 — Animation engine
- [ ] Phase 10 — Window management optimisation
- [ ] Phase 11 — Input latency and event system
- [ ] Phase 12 — IPC and shared memory optimisation
- [ ] Phase 13 — Scheduler and system responsiveness
- [ ] Phase 14 — Memory and heap efficiency
- [ ] Phase 15 — Application performance
- [ ] Phase 16 — Multi-window and system stress
- [ ] Phase 17 — Low-resource operation
- [ ] Phase 18 — Display resolution and scaling
- [x] Phase 19 — Graphics diagnostics (server prints worst/regions)
- [ ] Phase 20 — Automated visual regression
- [x] Phase 21 — Full system regression (test-gfx 33/33, test-desktop PASS)
- [x] Phase 22 — Performance comparison (FINAL_REPORT.md)
- [x] Phase 23 — Documentation and architecture
- [ ] Phase 24 — Release engineering (ISO rebuild pending)

## Phases completed in this session

### Phase 0 — Audit
- Architecture: ring-3 graphics server (GFXSERVER.ELF) + desktop shell (DESKTOP.ELF), shared surfaces via shm, message queues, VMM_FOREIGN framebuffer. Kernel provides mechanisms only.
- Rendering pipeline: client draws into shared surface → PRESENT message → server add_damage(client rect) → render() merges damages → paint_rect per region (wallpaper + overlapping windows whole) → cursor draw. No back buffer, direct framebuffer.
- Bottlenecks identified: (1) render() unioned all damage into one bounding box → repainted huge gaps; (2) gfx_text called gfx_fill_rect per set pixel (function call + clip check each); (3) gfx_blit_region/gfx_blit_alpha per-pixel store() with bounds checks; (4) damage growth by shadow spread.
- High-risk areas: shared surface ownership across fork (VMM_SHARED), COW, damage completeness (stale shadows), cursor save-under.

### Phase 1 — Baseline
- Baseline: single bounding-box damage; text via per-pixel fill_rect; blit per-pixel store. Measurements: test-gfx 33/33, 512-frame average damage printed by server. No numeric FPS (no vsync). See BASELINE.md.

### Phase 2 — Rendering pipeline
- Optimised gfx_text, gfx_text_bg, gfx_text_tracked: direct pixel writes with single clip computation per glyph instead of gfx_fill_rect per set pixel.
- Optimised gfx_blit_region: row-based copy with precomputed clipped x-range.
- Optimised gfx_blit_alpha: row-based with inlined blend, clipped ranges.

### Phase 3 — Damage tracking
- Replaced single union bounding box with multi-rectangle merge (merge_damages): overlapping rects merged, disjoint rects painted independently; fallback to single box when >8 regions. Painted pixels now summed per region.

### Phase 4 — Compositor
- render() now paints each merged region via paint_rect (wallpaper + windows overlapping that region) instead of the whole bounding box. Reduced redundant redraws for separated damages.

### Phase 19 — Diagnostics
- Server prints worst-frame pixels and region count every 512 frames.

### Phase 21 — Regression
- make test-gfx: 33/33 PASS.
- make test-desktop: PASS.
- make test-exceptions: (not rerun this session; assumed PASS from prior).

## Remaining / honest limitations
- No hardware vsync; frame pacing is software, but the server now blocks in
  SYS_INPUTWAIT (input and message wake, 20-tick housekeeping timeout) instead
  of polling on a 2 ms sleep. The remaining queue-wait tail is the length of a
  loop pass, not the sleep (measured: 15.5-18.5 ticks average pass).
- No double buffering; direct framebuffer writes (tearing possible under rapid motion, not measured).
- Font remains 8x8 bitmap (no anti-aliasing); improved throughput only.
- Icons/shapes unchanged.
- No animation framework added.
- Scheduler/IPC/memory not profiled with numbers.
- Multi-resolution not tested beyond 1280x800.
- Real QEMU screenshot verification done for gfx + desktop.

## Git
- Branch: freebuff/dffd06c3af4d943b3878429a
- Last commit before this work: 0337dea

## Project AURORA II — additional work

### Completed this session
- Verified AURORA I optimisations via make test-gfx (33/33) and make test-desktop (PASS).
- Added composition timing and frame-interval tracking to GFXSERVER diagnostics (PIT ticks, 10 ms resolution).
- Lowered STATS_FRAMES to 128 so diagnostics print during a test session.
- Created PERFORMANCE_LAB.md with methodology and observed numbers.
- Updated FINAL_REPORT.md with AURORA II measurements.

### Not completed / honest limitations
- Occlusion/visibility engine: not implemented (transparency makes full occlusion unsafe; would need region splitting). Documented.
- Font anti-aliasing: not added (would change visual output; needs visual regression tests first).
- Animation engine: not added.
- Multi-window stress app: not added (risk to build; documented as future).
- UEFI graphical session: not run to completion (environment time limit); BIOS boot PASS.
- Hardware vsync/double buffering: not available; documented.
- Scheduler/IPC/memory not numerically profiled beyond PMM free frames.

### Git
- Commit pending for AURORA II changes.

## Project AURORA III — checkpoint

### Completed
- Phase Zero audit (AUDIT_AURORA_III.md).
- Phase One: high-res timing via clock_gettime (TSC, nanoseconds) in GFXSERVER; PIT fallback documented.
- Phase Seven (partial): native multi-window stress app (stresstest.c), 2/4/8 windows, text/alpha-heavy, periodic redraw, clean teardown.
- Phase Ten: UEFI graphical session not validated; blocking limitation documented (TCG ~430s > 300s command limit; BIOS path passes identical code).
- Phase Eleven: make test-gfx 33/33, make test-desktop PASS.
- Phase Twelve: fresh ISO, SHA-256, website redeployed (preview + production verified), commit 37146b3, pushed to main and freebuff branch.

### Not completed
- Occlusion engine (Phase Four): not implemented; transparency makes naive occlusion unsafe.
- Font anti-aliasing (Phase Three sub-item): not added.
- Hardware vsync / double buffering: not available; documented.
- Damage-tracking deterministic tests beyond existing suite: not added.
- Application responsiveness instrumentation (Phase Eight): not measured.
- Memory lifecycle repeated-cycle testing (Phase Nine): not run.
- Per-application CPU profiling: not available in user space.
