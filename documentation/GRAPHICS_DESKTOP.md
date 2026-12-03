# EchOS graphics engine, window manager and desktop (kernel, Milestone 19)

> **This document describes the Milestone 19 kernel-space desktop, which is
> still built and still boots as entry 6 (the recovery console). Since
> Milestone 20 the window system itself runs in ring 3; the architecture,
> protocol, toolkit and desktop shell are documented in
> [GRAPHICS_ARCHITECTURE.md](GRAPHICS_ARCHITECTURE.md),
> [GRAPHICS_SERVER.md](GRAPHICS_SERVER.md),
> [WINDOW_MANAGER.md](WINDOW_MANAGER.md),
> [GUI_TOOLKIT.md](GUI_TOOLKIT.md),
> [INPUT_ARCHITECTURE.md](INPUT_ARCHITECTURE.md),
> [DESKTOP_ARCHITECTURE.md](DESKTOP_ARCHITECTURE.md) and
> [GRAPHICS_TESTING.md](GRAPHICS_TESTING.md)

Milestone 19 turns the framebuffer primitives that existed since Milestone 5
into three real layers:

```text
desktop shell   wallpaper, panel, launcher, applications, cursor, event loop
window manager  windows, z-order, focus, decorations, damage, composition
surfaces        pixel buffers, clipping, rasterisers, alpha blending, text
framebuffer     the linear framebuffer Limine reports (32 bpp RGB, 1280x800)
```

Everything above the framebuffer is plain freestanding C in the kernel, built
with the same flags as the rest of the kernel (`-mgeneral-regs-only`, so every
rasteriser is integer-only). Nothing is a picture: the desktop draws its
frames from values read out of the kernel at the moment of drawing, and both a
boot-time self-test and a QEMU test with real injected input and real
screendumps check the result.

| Source | Lines | What it is |
| --- | --- | --- |
| `kernel/include/echos/gfx.h` | 93 | surface and primitive API |
| `kernel/gfx/surface.c` | 474 | surface lifetime, clipping, rasterisers, blending, text |
| `kernel/include/echos/wm.h` | 96 | window, manager and composition API |
| `kernel/gfx/wm.c` | 543 | windows, z-order, focus, decorations, damage, present |
| `kernel/include/echos/desktop.h` | 23 | desktop entry point and self-test |
| `kernel/desktop/desktop.c` | 1110 | wallpaper, panel, launcher, applications, cursor, loop |
| `scripts/test-desktop.sh` | 346 | the QEMU test (input + screendumps + pixel checks) |

Modified: `kernel/drivers/console.c` (`console_detach_framebuffer()`),
`kernel/main.c` (self-test and the `echos.desktop=1` entry),
`boot/limine.conf` (entry 6), `Makefile` (`make test-desktop`) and
`tests/expected/{bios,uefi}.txt` (the new `SELFTEST` line).

## Surfaces

A surface is a rectangle of 32-bit pixels in `0x00RRGGBB` order with a row
stride in pixels, and it may wrap memory it does not own:

- `gfx_surface_create()` allocates zeroed pixels from the kernel heap (the
  limit is 16 M pixels, so a size overflow is refused, not wrapped);
- `gfx_surface_wrap()` wraps memory owned by someone else, which is how the
  framebuffer (stride `pitch / 4`) and every window's client area are used;
- `gfx_surface_destroy()` frees only pixels the surface owns, so wrapping the
  framebuffer can never hand the screen memory back to the allocator.

**Clipping is the invariant of the whole renderer.** Every primitive ends in
`store()`, which rejects a pixel outside the surface bounds or outside the
active clip rectangle. That is why:

- a rectangle with a negative origin is clipped, not wrapped around;
- a primitive cannot draw over the panel or outside a client area;
- presenting a damaged rectangle cannot write a pixel outside it.

## Primitives

| Function | Semantics |
| --- | --- |
| `gfx_fill_rect` | solid rectangle, clipped |
| `gfx_fill_rect_alpha` | source-over blend, see below |
| `gfx_gradient_vertical` / `_horizontal` | interpolation across the *rectangle*, both ends exact |
| `gfx_outline` | four rectangles of `thickness` pixels |
| `gfx_round_rect` | filled rectangle with the top/bottom `radius` rows inset |
| `gfx_line` | Bresenham, with a `thickness` square brush |
| `gfx_disc` | filled circle, one span per row |
| `gfx_blit` / `gfx_blit_alpha` / `gfx_blit_region` | copy a surface or a region, optional constant alpha |
| `gfx_text` / `gfx_text_bg` | 8x8 bitmap glyphs at an integer scale |

Two formulas are exact and are asserted at boot:

- **Blend**, `out = (src * a + dst * (255 - a) + 127) / 255` per channel,
  rounded to nearest. Half of red over blue is therefore `0x80007F`, not
  `0x800000`: the destination keeps the other half of its own blue.
- **Rounded corners**, for a row at distance `dy` from the corner circle
  centre the horizontal inset is `radius - floor(sqrt(radius^2 - dy^2))`, so a
  4-pixel radius rectangle at (10,10) starts at x=14 on its first row and is
  full width from row 4 to row 15.

`gfx_isqrt()` is an integer square root (bit-by-bit, no floating point).

## Windows

A window owns a **client surface** that the application draws into. The
window manager owns the decorations and never draws into the client: a
1-pixel border, a title bar with the title and two buttons (close, maximise),
and a drop shadow drawn with alpha so the wallpaper still shows through.

The frame is derived from the client:

```text
frame.w = client.w + 2 * 1
frame.h = client.h + 2 * 1 + 26          (title bar)
client  = (frame.x + 1, frame.y + 1 + 26)
```

Operations: `wm_open`, `wm_close`, `wm_raise`, `wm_focus`, `wm_focus_next`,
`wm_move` (clamped to the screen and below the panel's work area), `wm_resize`
(a new client surface), `wm_minimize` / `wm_unminimize`,
`wm_maximize` / `wm_unmaximize`, `wm_at` (topmost hit test), and the title and
button hit tests.

**One contract is explicit and tested:** the window manager never erases the
pixels of a closed, moved or minimised window, because it does not know what
is under it. The caller must repair the vacated area. In the desktop that
repair is `desktop_mark()`, which repaints the wallpaper and adds the same
rectangle to the damage. The boot self-test follows the same contract, which
is why it repaints the vacated frame before recomposing.

## Composition and damage

`wm_compose()` draws every visible, mapped window that intersects the
accumulated damage rectangle, bottom to top. `wm_present()` copies exactly
that rectangle from the composition buffer to the screen and clears it.

Damage is a single bounding rectangle accumulated with a union. That keeps the
code small and auditable, at the cost of presenting the bounding box rather
than several disjoint rectangles. `wm->presented_pixels` counts what actually
reached the screen, so a regression that presents everything is visible in the
numbers.

The desktop composes a frame as:

1. repair the wallpaper over the damage (the gradient is a function of the
   row, so a repair reproduces the boot pixels — asserted at boot),
2. compose the windows,
3. draw the panel (always: it is one 32-pixel band, so it costs nothing),
4. draw the launcher while it is open,
5. draw the cursor with save-under,
6. present the damage.

## The desktop

- **Wallpaper**: a vertical gradient from `0x0C1220` to `0x1A2C42` across the
  whole surface height. The first version interpolated across the *damaged
  rectangle*, so every repair produced a slightly different gradient; the
  QEMU test caught it (the pixel at (10,40) after closing the launcher did
  not match the boot gradient) and the boot self-test now asserts that a
  strip repair equals a full paint.
- **Panel** (32 px): the `EchOS` start button, one button per running
  application (with the focused one highlighted and outlined), a network
  indicator (`NET` green only when `net_link_up()` *and* `net_dhcp_bound()`
  are both true, `NO NET` grey otherwise) and the boot uptime from the PIT.
  There is no wall clock because the kernel has no RTC driver.
- **Launcher**: opened by the start button (or closed with Escape), three
  items, a hover highlight under the pointer, and a click on an item focuses
  and raises that application, restoring it first if it was minimised.
- **Applications** draw into their own client surface:
  - *System Monitor*: uptime and milliseconds from the PIT, tick count, heap
    used and free, processes and threads created, free physical frames, and
    the syscall count — all read live;
  - *Files*: the real root directory through `vfs_lookup("/")` and
    `vfs_readdir()`, with names, `<dir>` markers and byte sizes;
  - *About EchOS*: the version, `x86_64 freestanding C17`, the screen size
    and the composition buffer size.
- **Input**: the PS/2 mouse moves the cursor (relative deltas, clamped to the
  screen, `dy` positive up); the left button press edge is a click; a press
  in a title bar starts a drag; Tab cycles the focus to the next window and
  Escape closes the launcher. Keys are read from the PS/2 queue, which still
  runs through IRQ1 into the driver's own queue. The terminal line
  discipline is not used while the desktop owns the screen.
- **Cursor**: 12x18 bitmap arrow, white with a black outline, drawn with
  save-under so restoring the saved pixels removes it exactly.

## Verification

### Boot self-test (every boot, both firmwares)

`desktop_self_test()` runs before any hardware is initialised, draws into its
own heap-free static surfaces and checks **72 exact conditions**:

- blend rounding at both ends and at the midpoint (`0x80007F`);
- clipping: a full-surface fill only lands inside the clip, four pixels
  outside and on each edge are checked;
- a negative-origin rectangle is clipped, not wrapped;
- gradient ends exact, constant per row, strictly between in the middle;
- rounded corners: cut corner, first and last inset pixels, middle rows;
- disc: the four cardinal points and two pixels outside the radius;
- alpha rectangle over a known background (`0x808080`);
- text: the leftmost column of `A` clear, second column set, `gfx_text_width`;
- wallpaper: a 10-row repair equals the same rows of a full paint, the
  pixels above and below the repair are untouched, and both gradient ends
  are exact;
- blit region: the copied rectangle changes, nothing else does;
- windows: z-order at an overlap point, focus raising, `wm_focus_next`,
  move clamping to the work area, hit testing, minimise then focus fallback,
  close and repaint, and a present that copies exactly 100 pixels and leaves
  the rest of the screen white, with a second present drawing nothing.

The number of these checks is not a claim of completeness: they cover the
geometry, blending and z-order rules, not every pixel of every frame.

The self-test also requires the heap to end at the value it started with, so
a leaked surface fails the boot.

### QEMU test (`make test-desktop`)

`scripts/test-desktop.sh` builds an ISO whose default entry is 6
(`echos.desktop=1`), boots it with `-display none`, waits for
`Desktop    : ready`, then drives it through the QEMU monitor:

| Step | Input | Check |
| --- | --- | --- |
| 1 | none | screendump: 1280x800, more than 40 colours, panel at (600,8), wallpaper gradient at (5,300) and (5,700), Files on top at (400,320), the cursor is white pixels at the centre |
| 2 | 30 × `mouse_move -100 -100` | the pointer saturates into the corner, so the next clicks are deterministic |
| 3 | move to (46,16), click | the launcher is drawn at (10,40) |
| 4 | click again | the launcher is gone and no window changed |
| 5 | move to (100,16), click | the System Monitor taskbar button raised that window, so (400,320) changed from the Files colour to the Monitor colour, and the panel is still drawn |
| 6 | `sendkey tab` | the focus moved to the next window (`About EchOS`) |

The serial log must also contain the nine desktop reports and the new
`SELFTEST` line, and must not contain `KERNEL PANIC`.

This is a test of the real pipeline: QEMU PS/2 device → IRQ1/IRQ12 → PIC
cascade → IDT → the PS/2 driver → the desktop loop → the compositor → the
framebuffer → QEMU's display surface → the screendump.

Result in this environment: **PASS**, 9 serial reports and 12 screendump
checks. The boot frame and the launcher frame are in
`documentation/screenshots/qemu-desktop.png` and
`documentation/screenshots/qemu-desktop-launcher.png`; both are conversions
of real `screendump` output, not drawings.

## What is not implemented

The layers are real but the scope is narrow, and these points are not claims
of a complete desktop:

- The applications are kernel functions that draw into client surfaces. They
  are not separate processes, they cannot block, and there is no surface or
  input protocol between a user application and the compositor. A ring 3
  program cannot open a window yet.
- There is no GPU acceleration, no page flipping, no vsync and no separate
  render thread: composition is software, on the scheduler's idle path, and
  one frame is a synchronous copy to the framebuffer.
- The damage rectangle is a single bounding box, not a list of rectangles.
- Windows have no resize handles in the UI (the API exists), no snapping, no
  tiling, no title-bar double-click, no per-window cursor shapes and no
  window menu. Maximise and close are the only buttons.
- The client content is not preserved across a resize or a maximise: the
  client surface is reallocated, which is why the desktop re-renders the
  application afterwards.
- Only 32 bpp RGB framebuffers with the standard channel shifts (R 16, G 8,
  B 0) are supported; anything else refuses to start and says so on serial.
- One display, one resolution, no HiDPI scaling, no DPMS/screen blanking, no
  screenshots from inside the desktop, no clipboard, no drag and drop of
  content, no notifications, no lock screen and no user session.
- The desktop is entered only by `echos.desktop=1`; a normal boot still ends
  on the framebuffer text console.
- No physical hardware has been tested: every frame here comes from QEMU's
  emulated framebuffer and PS/2 devices.
