#!/bin/sh
# EchOS — desktop environment test (Milestone 19).
#
# Boots entry 6 (`echos.desktop=1`), waits for the compositor's own "ready"
# line, then drives it through the QEMU monitor exactly like a user would:
#
#   1. screendump  — the boot frame: panel, wallpaper, three windows, cursor
#   2. click Start — the launcher opens;  screendump must show it
#   3. click again — the launcher closes;  screendump must show it gone
#   4. click the System Monitor taskbar button — that window is raised, so
#      the pixel where it overlaps the Files window must change to the
#      monitor's own client colour
#   5. sendkey Tab — focus cycles to the next window
#
# The screendumps are compared pixel by pixel in Python, so a compositor that
# draws nothing, draws the wrong z-order or ignores input cannot pass. The
# serial log is checked for the desktop's own reports and for a clean boot.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BASE_ROOT="build/iso_root"
ROOT="build/iso_root_desktop"
ISO="build/echos-desktop.iso"
LOG="build/serial-desktop.log"
SOCKET="build/monitor-desktop.sock"
SHOT_DIR="build/desktop"
SHOT_BOOT="$SHOT_DIR/frame-boot.ppm"
SHOT_LAUNCHER="$SHOT_DIR/frame-launcher.ppm"
SHOT_CLOSED="$SHOT_DIR/frame-closed.ppm"
SHOT_RAISED="$SHOT_DIR/frame-raised.ppm"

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

rm -rf "$ROOT" "$ISO" "$LOG" "$SOCKET" "$SHOT_DIR"
mkdir -p "$SHOT_DIR"
cp -r "$BASE_ROOT" "$ROOT"

# Global options must sit before the first menu entry. Entry 6 is the desktop.
awk -v entry=6 '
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

echo "booting the desktop entry 6 in QEMU (BIOS)"
ECHOS_ISO="$ISO" ECHOS_SERIAL="file:$LOG" ECHOS_DISPLAY=none \
    ECHOS_MONITOR="unix:$SOCKET,server,nowait" \
    timeout -k 2 60 scripts/run-qemu.sh bios >/dev/null 2>&1 &
qemu_pid=$!

waited=0
while [ "$waited" -lt 100 ]; do
    if [ -f "$LOG" ] && grep -q "Desktop    : ready" "$LOG" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$qemu_pid" 2>/dev/null; then
        break
    fi
    sleep 0.5
    waited=$((waited + 1))
done

if ! grep -q "Desktop    : ready" "$LOG" 2>/dev/null; then
    echo "FAIL: the desktop never became ready"
    if [ -f "$LOG" ]; then
        echo "----- last 30 serial lines -----"
        tail -n 30 "$LOG"
    fi
    exit 1
fi

python3 - "$SOCKET" "$SHOT_BOOT" "$SHOT_LAUNCHER" "$SHOT_CLOSED" "$SHOT_RAISED" <<'PY'
import os
import socket
import sys
import time

path, shot_boot, shot_launcher, shot_closed, shot_raised = sys.argv[1:6]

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


def screendump(target):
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


# The boot frame first, while the pointer is still where the desktop put it
# (the centre of the screen).
screendump(shot_boot)

# Then saturate the pointer into the top-left corner: 30 steps of 100 pixels
# clamp the cursor at (0,0) whatever its starting position was, so the clicks
# below land on known coordinates.
for _ in range(30):
    run("mouse_move -100 -100", 0.02)
time.sleep(0.4)

# Move to the Start button and click: the launcher opens.
run("mouse_move 46 16")
time.sleep(0.3)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
screendump(shot_launcher)

# Click the Start button again: the launcher closes.
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
screendump(shot_closed)

# The System Monitor taskbar button: it is raised above the Files window.
run("mouse_move 54 0", 0.2)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
screendump(shot_raised)

# Tab cycles the focus.
run("sendkey tab", 0.4)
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

require "Desktop    : screen"
require "Desktop    : ready"
require "Desktop    : launcher opened"
require "Desktop    : click at (46,16) -> start button"
require "Desktop    : click at (46,16) -> launcher closed"
require "Desktop    : click at (100,16) -> taskbar 'System Monitor'"
require "Desktop    : focus -> 'System Monitor'"
require "Desktop    : key Tab -> focus 'About EchOS'"
require "SELFTEST    : gfx, blending, clipping, text and windows ok"

if grep -Fq "KERNEL PANIC" "$LOG"; then
    echo "  FAIL  kernel panic reported on serial"
    fail=1
fi

python3 - "$SHOT_DIR" <<'PY'
import os
import sys

directory = sys.argv[1]

WALL_TOP = (0x0C, 0x12, 0x20)
WALL_BOTTOM = (0x1A, 0x2C, 0x42)
PANEL = (0x0E, 0x15, 0x1D)
LAUNCHER = (0x12, 0x1B, 0x25)
MONITOR = (0x12, 0x1A, 0x24)
FILES = (0x16, 0x1E, 0x2A)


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


def blend(dst, src, alpha):
    out = []
    for shift in (16, 8, 0):
        s = (src >> shift) & 0xFF
        d = (dst >> shift) & 0xFF
        out.append((s * alpha + d * (255 - alpha) + 127) // 255)
    return tuple(out)


def wallpaper(y, height):
    alpha = (y * 255) // (height - 1)
    return blend(
        (WALL_TOP[0] << 16) | (WALL_TOP[1] << 8) | WALL_TOP[2],
        (WALL_BOTTOM[0] << 16) | (WALL_BOTTOM[1] << 8) | WALL_BOTTOM[2],
        alpha,
    )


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
closed = load("frame-closed.ppm")
raised = load("frame-raised.ppm")

width, height, pixels = boot
check(width >= 640 and height >= 480,
      "screendump is %dx%d" % (width, height))
check(len(set(pixels[i:i + 3] for i in range(0, len(pixels), 3))) > 40,
      "the frame uses more than 40 distinct colours")

check(pixel(boot, 600, 8) == PANEL, "the panel is drawn at the top")
check(pixel(boot, 5, 300) == wallpaper(300, height),
      "the wallpaper gradient is drawn where no window covers it")
check(pixel(boot, 5, 700) == wallpaper(700, height),
      "the wallpaper gradient matches the second band")
check(pixel(boot, 400, 320) == FILES,
      "the Files window is on top at the overlap")

cursor_white = 0
for y in range(390, 420):
    for x in range(630, 660):
        if pixel(boot, x, y) == (255, 255, 255):
            cursor_white += 1
check(cursor_white > 10, "the mouse cursor is visible at the screen centre")

check(pixel(launcher, 10, 40) == LAUNCHER,
      "the launcher is drawn after clicking Start")
check(pixel(closed, 10, 40) == wallpaper(40, height),
      "the launcher is gone after the second click")
check(pixel(closed, 400, 320) == FILES, "closing the launcher changed no window")

check(pixel(raised, 400, 320) == MONITOR,
      "the System Monitor click raised that window above Files")
check(pixel(raised, 600, 8) == PANEL, "the panel is still drawn after the click")

if failures:
    raise SystemExit("FAIL: %d screendump check(s) failed" % failures)
PY
if [ $? -ne 0 ]; then
    fail=1
fi

if [ "$fail" -ne 0 ]; then
    echo "FAIL: desktop test (serial log: $LOG, screendumps: $SHOT_DIR)"
    echo "----- last 30 serial lines -----"
    tail -n 30 "$LOG"
    exit 1
fi

echo "PASS: desktop composition, launcher, z-order and input verified"
echo "      (serial log: $LOG, screendumps: $SHOT_DIR)"
