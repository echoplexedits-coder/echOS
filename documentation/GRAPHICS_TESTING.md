# Testing the graphics session

## The redesigned session (2026)

`scripts/test-gfx.sh` was rewritten for the new shell. It boots entry 7, drives
the desktop with real pointer input and checks both the serial log and the
pixels of every screendump:

1. boot — the graphics server and shell start; the menu bar is 1280x30; the
   dock is a floating panel with six tiles; the dock glass is measurably
   lighter than the wallpaper behind it; the wallpaper is drawn at both edges.
2. menu bar — clicking *File* opens a real dropdown window; the menu panel has
   visible pixels below the title.
3. dock — the logo opens the launcher above the dock; the panel draws.
4. launching — the Files tile forks `FILES.ELF`, which creates its own window.
5. Control Centre — the panel opens, its glass is brighter than the desktop
   underneath, and its header row draws visible content over that glass
   (a bright-pixel count in the header band, not a log line).
6. Settings — launches from the dock and reports its six pages.
7. decorations — zoom, restore and minimise each reach the window manager,
   confirmed by the server's own log lines.

The harness positions the pointer with a closed loop: the guest sees a relative,
accelerated PS/2 mouse, so every move is walked in short steps and the graphics
server's middle-button position report (`GfxServer : pointer (x,y)`) is read
back from the serial log before the click is sent. Screendumps are repeated
until two frames agree, so a capture never lands halfway through a composition.

A run takes about two minutes and leaves `build/serial-gfx.log` and
`build/gfx/frame-*.ppm` behind; the images used in the README are converted
from those frames.


`scripts/test-gfx.sh` boots the ISO in QEMU on the graphics entry
(`echos.gfx=1`) and then drives the session through QEMU's **monitor**
protocol with real injected input and real screendumps. It is a Makefile
target:

```sh
make test-gfx
```

A run takes about 90 seconds and leaves `build/serial-gfx.log` and the
screendumps in `build/gfx/frame-*.ppm` behind. The harness is
`scripts/test-desktop.sh` (Milestone 19) with a different entry and a
different set of checks.

## Driving QEMU

The serial console is a file (`-serial file:...`), so input on the console
would not reach the kernel anyway; the QEMU monitor is the only way to type
into the guest. Two details matter:

- **mouse moves are relative.** `mouse_move` moves the pointer by a delta,
  and QEMU silently drops part of a single move larger than about 250 px. The
  script therefore saturates the pointer into the top-left corner (60 moves of
  `-100,-100`) and then approaches the target in steps of at most 100 px. A
  single large move is what drifts.
- **the monitor commands are asynchronous.** Each command is followed by a
  short `time.sleep()`; a screendump after a move waits longer than the
  server's redraw (a few milliseconds) because the injection and the
  compositing run at different times in three processes.

## The checks

Every check is an assertion about the serial log or a screendump, and a
failed check is printed, never swallowed:

| Check | Evidence |
| --- | --- |
| the server runs | `ready, compositing in ring 3`, `screen 1280x800, 32 bits per pixel` |
| the shell runs | `Desktop    : user-space shell pid 120 on a 1280x800 screen` |
| the dock and launcher exist | `window 1 'Dock'`, `window 2 'Launcher'`, their `348x58` / `388x280` geometry |
| the launcher opens and closes | `launcher opened`, Escape, `launcher closed` |
| the search filters | `launcher search 'fi', 1 of 3 applications` |
| an application starts | `started 'Files' pid`, `window 4 'Files' from pid` |
| the key is routed | `key 57 -> window 6 ('System Monitor')` |
| the close box works | `close requested, exiting`, `window N (...) closed` |
| a crash is cleaned up | `force quit 'System Monitor'`, `exited, 1 window(s) removed` |
| Settings runs | `Settings   : window`, `saved the light theme to /SETTINGS.CFG` |
| the card is a real window | `window 3 'Notification' from pid`, `notification 'Files' (started)` |
| the four mechanisms | `SELFTEST    : graphics IPC ...` |
| the screen is real | a 1280x800 screendump |
| the wallpaper is designed | six distinct `y` samples at `x = 0` |
| the dock is blended | the floating token over the wallpaper, not a hard cut |
| the launcher is drawn | floating body, accent search field, > 120 text pixels |
| the search filtered | one row of text at row 0, none at row 1 |
| the launcher closed | no floating pixels in the panel rectangle, boot frame restored |
| the Files body | `DS_WINDOW` at the centre, accent traffic lights, > 200 text pixels |
| the Settings body | `DS_WINDOW`, > 200 text pixels, accent controls |
| the monitor body | `DS_WINDOW` across its rectangle |
| the notification card | accent bar, > 60 text pixels, floating body |
| the window is gone | the wallpaper pixel is back at `(640, 700)` |

`The panel's button, the launcher's title bar and the monitor's close
box are found by geometry, so a change to a decoration's size breaks a
screendump check, not a log check.

## What is flaky, and why

- **Interleaved serial.** Three processes write to one console, and a
  `printf` in user space is several short writes. Episode 20 made the kernel
  assemble a whole line per process before writing it (and the write holds the
  timer off), so the log's lines are whole. Before that, the test's
  `require` strings were matched as fragments because two processes
  interleaved in mid-line; the fragments are kept, because a fragment is
  correct whether or not the fix is present.
- **Clock timing.** The screendumps are not taken at exact instants; a check
  reads a stable region (the wallpaper, a client's body), never the clock
  text, never an area a window might cover.
- **The close box is small.** It is 16x16 px and the saturated pointer is
  within a few pixels, so the click lands in the middle of the box, not at
  its edge.

## The redesigned shell

The Milestone 20 session is the dark design system: the dock is a 348x58
floating panel at the bottom centre, the launcher is 388x280 above it, and a
window is decorated by the server unless its owner is the desktop shell. The
test's coordinates are therefore derived from the shell's own geometry log
(`Desktop    : dock at (466,730) 348x58`, `Desktop    : launcher at
(446,434) 388x280`) and every window's close box is computed from the
server's `window N at (x,y) WxH` line, so a change to a window's cascade
position moves the click with it instead of breaking the test.

One resolution is covered: 1280x800, QEMU's default for the standard VGA.
`scripts/run-qemu.sh` accepts `ECHOS_RESOLUTION=WxH`, and the shell lays
itself out from the framebuffer size it is given, but the harness's
coordinates are for 1280x800 only; another size needs its own driver
coordinates and is **not** part of this test.

## What is not covered

- **UEFI.** The graphics entry has only been run on the BIOS path. The UEFI
  boot test has not completed inside this environment's 300 s command limit,
  so no UEFI graphics claim is made.
- **Restart recovery.** If the server dies the session has no supervisor, so
  there is nothing to test; it is documented in
  [GRAPHICS_ARCHITECTURE.md](GRAPHICS_ARCHITECTURE.md), not hidden.
- **Physical hardware**, high-DPI, multiple screens, and the network: not
  present.
