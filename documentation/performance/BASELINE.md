# EchOS Performance Baseline (Project AURORA)

Measured against commit 0337dea (final release milestone), before Aurora changes.

## Environment
- Resolution: 1280x800 (32 bpp, 0x00RRGGBB)
- QEMU emulated framebuffer + PS/2
- GCC 13.3.0 freestanding, -O2
- Graphics session: ring 3 GFXSERVER.ELF + DESKTOP.ELF

## Rendering (before)
- Damage model: single bounding rectangle union of all damage rects (render() collapsed damages[] into one union_rect). Every frame repainted the entire bounding box between smallest and largest damage, including empty gaps.
- Text: gfx_text called gfx_fill_rect (with full clip/bounds checks) for every set pixel of every glyph; 64 fill_rect calls per glyph worst case.
- Blit: gfx_blit_region called store() per pixel with inside() check per pixel.
- Alpha: gfx_blit_alpha per-pixel gfx_blend.
- Wallpaper: per-pixel wallpaper_pixel (integer, no tables) — unchanged, already a pure function enabling cheap partial repaint.
- Composition: paint_rect painted wallpaper then every window overlapping the damage rect in full (whole windows, never sliced).

## Responsiveness (before)
- Input: kernel PS/2 queue (64 entries) → SYS_INPUTPOLL polled every server iteration; nonblocking. No measured latency numbers available; no vsync. Frame production driven by damage presence (render() returns immediately when damage_count==0), so idle CPU from graphics path is ~0 when nothing changes.

## System resources (before)
- Windows: up to 20 (SERVER_WINDOWS), 16 in docs.
- Damage rects: up to 24 (DAMAGE_MAX), then collapse to full screen.
- IPC: 32-entry message queues, 1000-byte messages, nonblocking sends (EBUSY on full).
- Shared surfaces: shm objects, page-granular, released on last detach.

## Known limitations (before, unchanged)
- No vsync, no double buffering, no GPU.
- 8x8 bitmap font only, no anti-aliasing, no kerning.
- No animation framework.
- Single display, 1280x800 verified; other resolutions not exercised by automated tests.

## Baseline test results
- make test-gfx: 33/33 PASS
- make test-desktop: PASS
- make test-exceptions: PASS (prior session)
- BIOS boot: PASS; UEFI boot: PASS (prior session)

## Measurement method
- Server prints every 512 frames: frames, average damage px/frame, windows.
- No FPS counter (no vsync); "frame interval" = time between render() calls with damage, not a display refresh.
- presented_pixels (cumulative repainted pixels) tracked in server.
