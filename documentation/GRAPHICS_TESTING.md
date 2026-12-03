# Testing the graphics session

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

- **mouse moves are relative.** `mouse_move` moves the pointer by a delta, so
  the script saturates it into the top-left corner first (30 moves of
  `-100,-100`), then adds exactly one move to the target. A check that
  assumes an absolute position drifts by the size of the previous move.
- **the monitor commands are asynchronous.** Each command is followed by a
  short `time.sleep()`; a screendump after a move waits longer than the
  server's redraw (a few milliseconds) because the injection and the
  compositing run at different times in three processes.

## The checks

Every check is an assertion about the serial log or a screendump, and a
failed check is printed, never swallowed:

| Check | Evidence |
| --- | --- |
| the server runs | `ready, compositing in ring 3` |
| the shell runs | `Desktop    : user-space shell pid` |
| the launcher exists | `window 2 'Launcher'` |
| open/close the launcher | two clicks on `Apps`, the serial log |
| an application starts | `started 'System Monitor' pid`, `window 3` |
| the key is routed | `key 30 -> window 3 ('System Monitor')` |
| the close box works | `window 3 close requested`, `close requested, exiting` |
| a crash is cleaned up | `force quit`, `exited, 1 window(s) removed` |
| Files and Settings run | `Files      : window`, `Settings   : window` |
| the four mechanisms | `SELFTEST    : graphics IPC ...` |
| the screen is real | a 1280x800 screendump, > 40 colours |
| the panel is drawn | dangling pixel in the panel |
| the wallpaper | the gradient's two bands |
| the launcher is hidden | the pixel is wallpaper at boot |
| the cursor is drawn | the arrow's pixel |
| the launcher is drawn | the pixel is the launcher after a click |
| the monitor is drawn | a client pixel and its title bar |
| the panel stays on top | the panel pixel after an application appears |
| the Files body | a list pixel in the Files window |
| the Settings body | a form pixel in the Settings window |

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

## What is not covered

- **UEFI.** The graphics entry has only been run on the BIOS path. The UEFI
  boot test has not completed inside this environment's 300 s command limit,
  so no UEFI graphics claim is made.
- **Restart recovery.** If the server dies the session has no supervisor, so
  there is nothing to test; it is documented in
  [GRAPHICS_ARCHITECTURE.md](GRAPHICS_ARCHITECTURE.md), not hidden.
- **Physical hardware**, high-DPI, multiple screens, and the network: not
  present.
