# Testing the graphics session

## Running the desktop checks

Build the ISO and test disk, then boot Limine entry 7 in headless QEMU.
**Each run rebuilds the FAT test disk.** Keep personal files in a separate
image.

```sh
make test-gfx
ECHOS_GFX_FIRMWARE=uefi make test-gfx
```

The first command uses BIOS and writes `build/serial-gfx.log` and
`build/gfx/frame-*.ppm`. The UEFI run uses `build/serial-gfx-uefi.log`
and `build/gfx-uefi/`. The two runs use the same 62 assertions. Run them
one at a time because the build and disk preparation steps share files.

## What the checks exercise

1. The graphics server and shell start. The test samples the menu bar,
   wallpaper and floating Dock at 1280 by 800.
2. The File menu opens a dropdown and the Dock grid opens app search.
3. Files launches from the Dock. Search reaches zero results, Backspace
   corrects the query, and Enter previews a long filename. The test checks
   text pixels and confirms that copying a file over itself fails.
4. Space opens Quick Look. A second search locates `BIN`. Alt+Left and
   Alt+Right traverse history. Grid navigation reaches the last file.
5. Control Centre opens above Files. The test counts dark text pixels on
   its light header and compares samples of the glass, the exposed corner
   and the shadow on the opposite side of Files.
6. Settings changes from light to dark and back. The guest reports the
   saved preferences and the two screenshots show different header colours.
7. The green and yellow window controls zoom, restore and minimise Files. Alt+M should minimise Settings once Files
   has already been minimised.
8. Ctrl+Space filters the app list. Enter launches Terminal, Calculator,
   Text Editor and System Monitor in turn. Alt+W requests a close for each.
   The test checks the serial log for each window and captures its frame.

## How input and screenshots work

[`scripts/test-gfx.sh`](../scripts/test-gfx.sh) sends relative PS/2 pointer
movements and keyboard input over the QEMU monitor socket. The script reads
the guest's middle-button position report between short moves. It derives
target coordinates from the shell and server logs. A screenshot is retried
up to three times to allow the compositor to settle. The uptime display and
live graphs may still change between frames.

Convert a capture to a documentation image from the repository root.

```sh
python3 scripts/ppm-to-png.py build/gfx/frame-files.ppm documentation/screenshots/gfx-files.png
```

## Related checks

- `make test-surface test-damage test-latency` runs host tests for rendering,
  damage tracking and latency accounting.
- `make test-gfx-stress` runs a four-window client under BIOS. It checks
  overlapping paints, pixel colours, partial updates and the close
  acknowledgement for each window ID.
- `make test-desktop` exercises the earlier kernel desktop on entry 6.

These scripts cover QEMU with one virtual display. They do not measure
physical display quality, high-DPI scaling or recovery after a server crash.
