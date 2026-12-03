#!/bin/sh
# EchOS — user-space graphics test (Milestone 20).
#
# Boots entry 7 (`echos.gfx=1`), which starts the graphics server in ring 3,
# then drives it through the QEMU monitor exactly like a user would:
#
#   1. screendump  — wallpaper, the desktop panel and the cursor
#   2. click Start — the launcher window appears;  screendump must show it
#   3. click again — the launcher is hidden again
#   4. click Start and the first launcher row — the desktop forks and execs
#      the System Monitor, which asks the server for its own window
#   5. sendkey 'a' — the key must be routed to the focused window
#   6. click the monitor's close box — it exits; the kernel tells the server,
#      which removes the window; the screendump shows the wallpaper again
#
# The screendumps are compared pixel by pixel in Python, so a server that
# does not compose, a window that is not routed input or a client that is not
# removed cannot pass. The serial log is checked for the server's, the shell's
# and the application's own reports.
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
SHOT_CLOSED="$SHOT_DIR/frame-closed.ppm"
SHOT_APP="$SHOT_DIR/frame-app.ppm"
SHOT_CLOSE="$SHOT_DIR/frame-close.ppm"
SHOT_FILES="$SHOT_DIR/frame-files.ppm"
SHOT_SETTINGS="$SHOT_DIR/frame-settings.ppm"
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
if [ ! -f build/testdisk.img ]; then
    echo "error: run 'make testdisk' first" >&2
    exit 1
fi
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

echo "booting the graphics session (entry 7) in QEMU (BIOS)"
ECHOS_ISO="$ISO" ECHOS_SERIAL="file:$LOG" ECHOS_DISPLAY=none \
    ECHOS_MONITOR="unix:$SOCKET,server,nowait" \
    ECHOS_DISK="$DISK" \
    timeout -k 2 90 scripts/run-qemu.sh bios >/dev/null 2>&1 &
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

python3 - "$SOCKET" "$SHOT_BOOT" "$SHOT_LAUNCHER" "$SHOT_CLOSED" "$SHOT_APP" "$SHOT_CLOSE" "$SHOT_EXIT" "$SHOT_FILES" "$SHOT_SETTINGS" <<'PY'
import os
import socket
import sys
import time

path, shot_boot, shot_launcher, shot_closed, shot_app, shot_close, shot_exit, shot_files, shot_settings = sys.argv[1:10]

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


# The boot frame: wallpaper, panel, launcher hidden, cursor at the centre.
screendump(shot_boot)

# Saturate the pointer into the top-left corner before every click, then
# move by the target's coordinates in one step: QEMU's mouse_move is
# relative, so the saturation is what makes every click land where it says.
def at(x, y):
    for _ in range(30):
        run("mouse_move -100 -100", 0.02)
    time.sleep(0.3)
    run("mouse_move %d %d" % (x, y), 0.2)
    time.sleep(0.2)


# Click Start: the launcher opens.
at(46, 16)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
time.sleep(0.6)
screendump(shot_launcher)

# Click Start again: the launcher closes.
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
time.sleep(0.6)
screendump(shot_closed)

# Open the launcher, then click its first row: the desktop forks and execs
# the System Monitor. The launcher is at (6,60); its rows start 38 px down.
at(46, 16)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
time.sleep(0.5)
at(46, 112)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
time.sleep(3.0)
screendump(shot_app)

# A key must reach the focused window (the monitor's window).
run("sendkey a", 0.5)

# Close the monitor through its own close box: (70+460-16, 120-24+4).
at(514, 100)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
time.sleep(2.0)
screendump(shot_close)

# Start it again from the launcher, then force quit it from the taskbar:
# right-click its taskbar button (the first one, at 94..244 x 6..26). The
# process dies without closing its window, so only the kernel's exit
# notification can remove it.
at(46, 16)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
time.sleep(0.5)
at(46, 112)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
time.sleep(3.0)
at(150, 16)
run("mouse_button 2", 0.2)
run("mouse_button 0", 0.3)
time.sleep(2.0)
screendump(shot_exit)

# Launch Files (the launcher's second row) and close it: a second real
# application, drawing real VFS entries into its own surface.
at(46, 16)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
time.sleep(0.5)
at(46, 142)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
time.sleep(3.0)
screendump(shot_files)
at(804, 210)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
time.sleep(2.0)

# Launch Settings (the launcher's third row) and close it: a third real
# application, whose theme control writes /SETTINGS.CFG.
at(46, 16)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
time.sleep(0.5)
at(46, 172)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
time.sleep(3.0)
screendump(shot_settings)
at(984, 140)
run("mouse_button 1", 0.2)
run("mouse_button 0", 0.3)
time.sleep(2.0)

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

require "graphics server pid"
require "ready, compositing in ring 3"
require "desktop shell is pid"
require "user-space shell pid"
require "panel 32 px, launcher 280 px, 3 applications"
require "window 1 'Panel'"
require "window 2 'Launcher'"
require "launcher opened"
require "launcher closed"
require "started 'System Monitor'"
require "window 3 'System Monitor'"
require "window 3 (pid"
require "key "
require "window 3 close requested"
require "close requested, exiting"
require "force quit 'System Monitor'"
require "Files      : window"
require "Settings   : window"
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

WALL_TOP = (0x0C, 0x12, 0x20)
WALL_BOTTOM = (0x1A, 0x2C, 0x42)
PANEL = (0x0E, 0x15, 0x1D)
MONITOR_HEADER = (0x1B, 0x28, 0x38)
LAUNCHER_HEADER = (0x1B, 0x28, 0x38)
FILES_BODY = (0x11, 0x16, 0x1E)
SETTINGS_BODY = (0x11, 0x16, 0x1E)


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
app = load("frame-app.ppm")
closed_app = load("frame-close.ppm")
exited = load("frame-exit.ppm")
files = load("frame-files.ppm")
settings = load("frame-settings.ppm")

width, height, pixels = boot
check(width >= 640 and height >= 480,
      "screendump is %dx%d" % (width, height))
check(len(set(pixels[i:i + 3] for i in range(0, len(pixels), 3))) > 40,
      "the frame uses more than 40 distinct colours")

check(pixel(boot, 600, 8) == PANEL, "the panel is drawn by the desktop shell")
check(pixel(boot, 5, 300) == wallpaper(300, height),
      "the wallpaper is drawn where no window covers it")
check(pixel(boot, 5, 700) == wallpaper(700, height),
      "the wallpaper gradient matches the second band")
check(pixel(boot, 46, 112) == wallpaper(112, height),
      "the launcher is hidden at boot")

cursor_white = 0
for y in range(390, 420):
    for x in range(630, 660):
        if pixel(boot, x, y) == (255, 255, 255):
            cursor_white += 1
check(cursor_white > 10, "the cursor is drawn by the graphics server")

check(pixel(launcher, 250, 70) == LAUNCHER_HEADER,
      "the launcher window is drawn after clicking Start")
check(pixel(closed, 250, 70) == wallpaper(70, height),
      "the launcher is hidden after the second click")

check(pixel(app, 470, 150) == MONITOR_HEADER,
      "the System Monitor window is drawn by its own process")
check(pixel(app, 600, 8) == PANEL,
      "the panel stays drawn when the application appears")
check(pixel(closed_app, 470, 150) == wallpaper(150, height),
      "the monitor window is removed after its close box is clicked")
check(pixel(exited, 470, 150) == wallpaper(150, height),
      "a force-quit window is removed by the kernel notification")

check(pixel(files, 700, 500) == FILES_BODY, "the Files window is drawn by its own process")
check(pixel(settings, 600, 200) == SETTINGS_BODY, "the Settings window is drawn by its own process")

if failures:
    raise SystemExit("FAIL: %d screendump check(s) failed" % failures)
PY
if [ $? -ne 0 ]; then
    fail=1
fi

if [ "$fail" -ne 0 ]; then
    echo "FAIL: graphics session test (serial log: $LOG, screendumps: $SHOT_DIR)"
    echo "----- last 30 serial lines -----"
    tail -n 30 "$LOG"
    exit 1
fi

echo "PASS: ring 3 graphics server, desktop, applications, input and cleanup verified"
echo "      (serial log: $LOG, screendumps: $SHOT_DIR)"
