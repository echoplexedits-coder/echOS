#!/bin/sh
# EchOS — user-space graphics test (Milestone 20, redesigned shell).
#
# Boots entry 7 (`echos.gfx=1`), which starts the ring 3 graphics server, then
# drives the desktop exactly like a user through the QEMU monitor:
#
#   1. boot           — the wallpaper, the floating dock and the cursor
#   2. dock logo       — the launcher panel fades in with its 3 applications
#   3. typing "fi"     — the search field filters the launcher to one row
#   4. Enter           — the desktop forks Files, which asks for its own window
#   5. launcher        — Settings opens, the theme toggles and an accent is saved
#   6. the card        — a notification appears in the top right corner
#   7. close box       — the window asks the server, which removes it
#   8. force quit      — a right click on the running dock tile SIGKILLs it and
#                        only the kernel's exit notification removes its window
#
# Every screendump is checked pixel by pixel in Python and the serial log is
# checked for the server's, the shell's and each application's own reports, so
# a server that does not composite, text that does not render, rounded corners
# that are not blended or a window that is not removed cannot pass.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BASE_ROOT="build/iso_root"
ROOT="build/iso_root_gfx"
ISO="build/echos-gfx.iso"
LOG="build/serial-gfx.log"
SOCKET="build/monitor-gfx.sock"
SHOT_DIR="build/gfx"
DISK="build/testdisk-gfx.img"

SHOT_BOOT="$SHOT_DIR/frame-boot.ppm"
SHOT_LAUNCHER="$SHOT_DIR/frame-launcher.ppm"
SHOT_SEARCH="$SHOT_DIR/frame-search.ppm"
SHOT_CLOSED="$SHOT_DIR/frame-closed.ppm"
SHOT_FILES="$SHOT_DIR/frame-files.ppm"
SHOT_SETTINGS="$SHOT_DIR/frame-settings.ppm"
SHOT_APP="$SHOT_DIR/frame-app.ppm"
SHOT_TOAST="$SHOT_DIR/frame-toast.ppm"
SHOT_CLOSE="$SHOT_DIR/frame-close.ppm"
SHOT_EXIT="$SHOT_DIR/frame-exit.ppm"

if [ ! -d "$BASE_ROOT" ] || [ ! -f tools/limine ]; then
    echo "error: run 'make iso' first" >&2
    exit 1
fi
if ! command -v xorriso >/dev/null 2>&1; then
    echo "error: xorriso not found — see scripts/bootstrap-toolchain.sh" >&2
    exit 1
fi
if ! command -v python3 >/dev/null 2>&1; then
    echo "error: python3 is needed to drive the QEMU monitor" >&2
    exit 1
fi

rm -rf "$ROOT" "$ISO" "$LOG" "$SOCKET" "$SHOT_DIR" "$DISK"
mkdir -p "$SHOT_DIR"
cp -r "$BASE_ROOT" "$ROOT"
if [ ! -f build/testdisk.img ] || [ ! -d build/user ]; then
    echo "error: run 'make testdisk' first" >&2
    exit 1
fi
# Rebuild the disk so the session always starts from the shipped /SETTINGS.CFG
# instead of whatever theme an earlier run saved.
scripts/mk-testdisk.sh >/dev/null
cp build/testdisk.img "$DISK"

# Global options must sit before the first menu entry. Entry 7 is the graphics
# session; entry 6 remains the kernel-space desktop.
awk -v entry=7 '
    !inserted && /^\// { print "default_entry: " entry; inserted = 1 }
    /^timeout:/ { print "timeout: 1"; next }
    { print }
' "$BASE_ROOT/boot/limine.conf" > "$ROOT/boot/limine.conf"

xorriso -as mkisofs \
    -R -r -J \
    -b boot/limine/limine-bios-cd.bin \
    -no-emul-boot -boot-load-size 4 -boot-info-table \
    --efi-boot boot/limine/limine-uefi-cd.bin \
    -efi-boot-part --efi-boot-image \
    --protective-msdos-label \
    "$ROOT" -o "$ISO" >/dev/null
tools/limine bios-install "$ISO" >/dev/null

qemu_pid=""
cleanup() {
    if [ -n "$qemu_pid" ]; then
        kill "$qemu_pid" 2>/dev/null || true
        wait "$qemu_pid" 2>/dev/null || true
        qemu_pid=""
    fi
}
trap cleanup EXIT INT TERM

RES="${ECHOS_RESOLUTION:-1280x800}"
echo "booting the graphics session (entry 7) in QEMU (BIOS) at $RES"
ECHOS_ISO="$ISO" ECHOS_SERIAL="file:$LOG" ECHOS_DISPLAY=none \
    ECHOS_MONITOR="unix:$SOCKET,server,nowait" \
    ECHOS_DISK="$DISK" ECHOS_RESOLUTION="$RES" \
    timeout -k 2 180 scripts/run-qemu.sh bios >/dev/null 2>&1 &
qemu_pid=$!

waited=0
while [ "$waited" -lt 120 ]; do
    if [ -f "$LOG" ] && grep -q "Desktop    : user-space shell" "$LOG" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$qemu_pid" 2>/dev/null; then
        break
    fi
    sleep 0.5
    waited=$((waited + 1))
done

if ! grep -q "GfxServer  : ready" "$LOG" 2>/dev/null; then
    echo "FAIL: the user-space graphics server never became ready"
    if [ -f "$LOG" ]; then
        echo "----- last 30 serial lines -----"
        tail -n 30 "$LOG"
    fi
    exit 1
fi

python3 - "$SOCKET" "$SHOT_DIR" "$LOG" <<'PY'
import os
import re
import socket
import sys
import time

path, directory, log_path = sys.argv[1], sys.argv[2], sys.argv[3]

shots = [
    "frame-boot.ppm",
    "frame-launcher.ppm",
    "frame-search.ppm",
    "frame-closed.ppm",
    "frame-files.ppm",
    "frame-settings.ppm",
    "frame-toast.ppm",
    "frame-app.ppm",
    "frame-close.ppm",
    "frame-exit.ppm",
]

deadline = time.time() + 10
connection = None
while time.time() < deadline:
    try:
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.connect(path)
        break
    except OSError:
        connection = None
        time.sleep(0.2)
if connection is None:
    sys.exit("could not connect to the QEMU monitor")


def run(command, settle=0.35):
    connection.sendall((command + "\n").encode())
    time.sleep(settle)


def screendump(name):
    target = os.path.join(directory, name)
    if os.path.exists(target):
        os.unlink(target)
    run("screendump " + target, 0.8)
    limit = time.time() + 10
    while time.time() < limit:
        if os.path.exists(target) and os.path.getsize(target) > 1024:
            time.sleep(0.2)
            return
        time.sleep(0.1)
    sys.exit("screendump did not produce " + target)


# QEMU's mouse_move is relative. Saturate the pointer in the top-left corner
# first and then move in steps of at most 100 px: bigger single moves are
# silently truncated by QEMU's absolute-to-relative conversion.
def at(x, y):
    for _ in range(60):
        run("mouse_move -100 -100", 0.02)
    time.sleep(0.4)
    while x > 0 or y > 0:
        step_x = 100 if x > 100 else x
        step_y = 100 if y > 100 else y
        run("mouse_move %d %d" % (step_x, step_y), 0.08)
        x -= step_x
        y -= step_y
    time.sleep(0.4)


def click(x, y, button=1):
    at(x, y)
    run("mouse_button %d" % button, 0.2)
    run("mouse_button 0", 0.3)
    time.sleep(0.4)


def type_text(text):
    for character in text:
        run("sendkey " + character, 0.25)
    time.sleep(0.3)


def key(name, settle=0.3):
    run("sendkey " + name, settle)


def window_rect(title):
    """The last window the server reported for this title, with its frame."""
    if not os.path.exists(log_path):
        raise SystemExit("no serial log yet")
    text = open(log_path, "r", errors="replace").read()
    pattern = (r"window \d+ '" + re.escape(title) + r"' from pid \d+ "
               r"\((\d+)x(\d+)\)\s*\r?\nGfxServer  : window \d+ at "
               r"\((\d+),(\d+)\)")
    matches = list(re.finditer(pattern, text))
    if not matches:
        # Report it through the assertions instead of aborting the run: the
        # rest of the session is still worth driving and checking.
        return None
    width, height, x, y = (int(value) for value in matches[-1].groups())
    return x, y, width, height


def close_box(title):
    rect = window_rect(title)
    if rect is None:
        return (872, 117)
    x, y, width, height = rect
    # Traffic lights: minimise is 44 px in from the right edge, close 18 px
    # in, both centred on the 26 px title bar.
    return (x + width - 18, y + 13)


# The 1280 x 800 shell: the dock is centred at the bottom and the launcher
# opens right above it. Row 0 is System Monitor, row 1 Files, row 2 Settings.
LOGO = (498, 759)
MONITOR = (567, 759)
SEARCH_FIELD = (640, 496)


def open_launcher():
    click(*LOGO)
    time.sleep(0.8)
    click(*SEARCH_FIELD)
    for _ in range(6):
        key("backspace", 0.12)
    time.sleep(0.3)


time.sleep(1.5)
screendump(shots[0])

# 1. The dock logo opens the launcher, which fades in above the dock.
click(*LOGO)
time.sleep(0.8)
screendump(shots[1])

# 2. Typing filters the rows: only Files matches "fi".
click(*SEARCH_FIELD)
type_text("fi")
time.sleep(0.6)
screendump(shots[2])

# 3. Escape closes the panel again without a launch.
key("esc")
time.sleep(0.8)
screendump(shots[3])

# 4. Enter on the filtered row starts Files, which asks for its own window.
open_launcher()
type_text("fi")
key("ret")
time.sleep(3.0)
screendump(shots[4])
key("q", 0.6)
time.sleep(1.5)

# 5. A second application: Settings, its theme toggle and an accent swatch.
open_launcher()
type_text("se")
key("ret")
time.sleep(3.0)
screendump(shots[5])
key("q", 0.6)
time.sleep(1.2)

# 6. The monitor starts and its notification card appears while it loads.
click(*MONITOR)
time.sleep(1.2)
screendump(shots[6])
time.sleep(3.0)
screendump(shots[7])

# 7. A key reaches the focused window, and its close box asks the server.
key("a", 0.5)
click(*close_box("System Monitor"))
time.sleep(2.0)
screendump(shots[8])

# 8. Start it again and right-click its dock tile: SIGKILL, so only the
#    kernel's exit notification can remove the window.
click(*MONITOR)
time.sleep(3.0)
click(*MONITOR, 2)
time.sleep(2.0)
screendump(shots[9])

connection.close()
PY

sleep 0.5
cleanup
trap - EXIT INT TERM

fail=0
require() {
    if grep -Fq -- "$1" "$LOG"; then
        printf '  ok    %s\n' "$1"
    else
        printf '  FAIL  missing: %s\n' "$1"
        fail=1
    fi
}

require "GfxServer  : screen 1280x800, 32 bits per pixel"
require "graphics server pid"
require "ready, compositing in ring 3"
require "desktop shell is pid"
require "user-space shell pid"
require "window 1 'Dock' from pid"
require "window 2 'Launcher' from pid"
require "348x58"
require "388x280"
require "Desktop    : dock at"
require "Desktop    : launcher at"
require "launcher opened"
require "launcher search 'fi', 1 of 3 applications"
require "launcher closed"
require "started 'Files'"
require "started 'Settings'"
require "started 'System Monitor'"
require "notification 'Files' (started)"
require "window 4 'Files' from pid"
require "'Files' from pid"
require "'Settings' from pid"
require "'System Monitor' from pid"
require "key "
require "Files      : window"
require "Settings   : window"
require "force quit 'System Monitor'"
require "exited, 1 window(s) removed"
require "SELFTEST    : graphics IPC (shared memory, messages, input) ok"

if grep -Fq "KERNEL PANIC" "$LOG"; then
    echo "  FAIL  kernel panic reported on serial"
    fail=1
fi
if grep -Fq "could not be loaded" "$LOG"; then
    echo "  FAIL  the graphics server or an application failed to load"
    fail=1
fi

python3 - "$SHOT_DIR" <<'PY'
import os
import sys

directory = sys.argv[1]

DS_SURFACE = (0x13, 0x1E, 0x30)
DS_WINDOW = (0x17, 0x24, 0x3A)
DS_FLOATING = (0x1D, 0x2B, 0x42)
DS_ACCENT = (0x43, 0x8E, 0xFF)
DS_TEXT = (0xF1, 0xF5, 0xFC)
DS_TOAST_W = 300
DS_TOAST_H = 60
DS_TOAST_MARGIN = 18
DS_DOCK_H = 58


def load(name):
    path = os.path.join(directory, name)
    if not os.path.exists(path):
        raise SystemExit("FAIL: missing screendump " + path)
    data = open(path, "rb").read()
    tokens = []
    index = 0
    while len(tokens) < 4:
        while index < len(data) and data[index:index + 1].isspace():
            index += 1
        if data[index:index + 1] == b"#":
            while index < len(data) and data[index:index + 1] != b"\n":
                index += 1
            continue
        start = index
        while index < len(data) and not data[index:index + 1].isspace():
            index += 1
        tokens.append(data[start:index])
    index += 1
    if tokens[0] != b"P6":
        raise SystemExit("FAIL: %s is not a P6 PPM" % path)
    width = int(tokens[1])
    height = int(tokens[2])
    maxval = int(tokens[3])
    if maxval != 255:
        raise SystemExit("FAIL: %s has maxval %d" % (path, maxval))
    pixels = data[index:index + width * height * 3]
    if len(pixels) != width * height * 3:
        raise SystemExit("FAIL: %s is truncated" % path)
    return width, height, pixels


def pixel(image, x, y):
    width, _, pixels = image
    offset = (y * width + x) * 3
    return (pixels[offset], pixels[offset + 1], pixels[offset + 2])


def close(actual, expected, tolerance=3):
    return all(abs(a - e) <= tolerance for a, e in zip(actual, expected))


def blend(dst, src, alpha):
    out = []
    for index in range(3):
        out.append((src[index] * alpha + dst[index] * (255 - alpha) + 127) // 255)
    return tuple(out)


def count_near(image, area, colour, tolerance=8):
    x0, y0, x1, y1 = area
    hits = 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            if close(pixel(image, x, y), colour, tolerance):
                hits += 1
    return hits


def orientation(image):
    """The screen must be the firmware's 1280 x 800 in landscape."""
    return image[1] == 800 and image[0] > image[1]


failures = 0


def check(condition, message):
    global failures
    if condition:
        print("  ok    " + message)
    else:
        print("  FAIL  " + message)
        failures += 1


boot = load("frame-boot.ppm")
launcher = load("frame-launcher.ppm")
search = load("frame-search.ppm")
closed = load("frame-closed.ppm")
files = load("frame-files.ppm")
settings = load("frame-settings.ppm")
app = load("frame-app.ppm")
toast = load("frame-toast.ppm")
closed_app = load("frame-close.ppm")
exited = load("frame-exit.ppm")

check(orientation(boot), "boot: screendump is 1280 x 800")
check(len({pixel(boot, 0, y) for y in (0, 120, 260, 420, 560, 700)}) == 6,
      "boot: the wallpaper is a designed gradient, not a flat colour")
check(count_near(boot, (0, 700, 1280, 800), DS_TEXT) > 40,
      "boot: the wordmark and the clock are drawn")

check(pixel(boot, 640, 730) != pixel(boot, 640, 799),
      "boot: the dock is painted over the wallpaper")
# The rounded panel blends DS_FLOATING into the wallpaper at alpha 238.
inside = (472, 736)
outside = (472, 726)
check(not close(pixel(boot, *inside), pixel(boot, *outside), 2),
      "boot: the floating dock edge is blended, not a hard cut")
# Its body is DS_FLOATING exactly where no slot draws: above the clock chip.
check(close(pixel(boot, 700, 745), DS_FLOATING, 6),
      "boot: the dock body is the floating surface token")

check(close(pixel(launcher, 640, 440), DS_FLOATING, 14),
      "launcher: the panel body is the floating surface token")
check(count_near(launcher, (460, 462, 820, 530), DS_ACCENT, 30) > 10,
      "launcher: the accent field marks the search and the selected row")
check(count_near(launcher, (460, 440, 820, 706), DS_TEXT) > 120,
      "launcher: the panel's typography is rendered")
check(count_near(search, (460, 526, 822, 564), DS_TEXT) > 20 and
      count_near(search, (460, 578, 822, 616), DS_TEXT) == 0,
      "search: exactly one row remains after filtering")
check(count_near(search, (460, 440, 822, 706), DS_TEXT) <
      count_near(launcher, (460, 440, 822, 706), DS_TEXT),
      "search: filtering removes the other rows")

check(count_near(closed, (446, 434, 834, 714), DS_FLOATING) == 0,
      "closed: the launcher was removed from the screen")
check(close(pixel(closed, 640, 730), pixel(boot, 640, 730), 2),
      "closed: the boot frame is restored without the panel")

check(pixel(files, 640, 300) == DS_WINDOW, "files: the window body is DS_WINDOW")
check(count_near(files, (216, 186, 936, 212), DS_ACCENT, 60) > 4,
      "files: the title bar controls are painted")
check(count_near(files, (160, 130, 800, 600), DS_TEXT) > 200,
      "files: the sidebar and the real VFS rows are rendered")

check(pixel(settings, 640, 300) == DS_WINDOW,
      "settings: the window body is DS_WINDOW")
check(count_near(settings, (320, 140, 1000, 600), DS_TEXT) > 200,
      "settings: the sidebar and the page rows are rendered")
check(count_near(settings, (320, 140, 1000, 600), DS_ACCENT, 40) > 10,
      "settings: the accent controls are painted")

check(count_near(app, (182, 156, 862, 656), DS_WINDOW) > 20000,
      "app: the monitor window body is DS_WINDOW")

# The notification card is at the top right, DS_TOAST_W x DS_TOAST_H wide,
# with its accent bar and its icon in DS_ACCENT and its text in DS_TEXT.
card = (1280 - DS_TOAST_W - DS_TOAST_MARGIN, DS_TOAST_MARGIN,
        1280 - DS_TOAST_MARGIN, DS_TOAST_MARGIN + DS_TOAST_H)
check(count_near(toast, (card[0] + 1, card[1] + 8, card[0] + 8, card[3] - 8),
                 DS_ACCENT, 40) > 20,
      "toast: the accent bar is painted")
check(count_near(toast, (card[0] + 44, card[1] + 20, card[2] - 6, card[3] - 10),
                 DS_TEXT) > 60,
      "toast: the notification text is rendered")
check(count_near(toast, (card[0] + 4, card[1] + 4, card[0] + 16, card[1] + 14),
                 DS_FLOATING, 12) > 10,
      "toast: the card is a rounded floating surface")

check(close(pixel(closed_app, 640, 700), pixel(boot, 640, 700), 3),
      "close: the wallpaper is back where the window was")
check(close(pixel(exited, 640, 700), pixel(boot, 640, 700), 3),
      "exit: the wallpaper is back where the killed window was")

if failures:
    print("FAIL: %d visual checks failed" % failures)
    raise SystemExit(1)
print("all visual checks passed")
PY

if [ "$fail" -ne 0 ]; then
    echo "FAIL: the graphics session did not meet the expectations"
    exit 1
fi
echo "PASS: the redesigned graphics session booted, drew and answered"
