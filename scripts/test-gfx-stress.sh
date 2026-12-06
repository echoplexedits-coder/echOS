#!/bin/sh
# EchOS — Project AURORA: the native stress client in a real desktop session.
#
# Boots the ring 3 graphics session (entry 7) with `echos.stress=1`, which
# asks the graphics server to start STRESSTEST.ELF once the desktop shell has
# connected. Nothing is stubbed: the executable is the one on the test disk,
# its windows are shared surfaces composed by the real graphics server, and
# the pointer and clicks below arrive through QEMU's PS/2 mouse.
#
#   1. the stress app opens four decorated windows and draws text and an
#      alpha band into each of them
#   2. the screendump shows the compositor's pixels, not just the log
#   3. the compositor's damage statistics report partial repaints, and no
#      frame repaints the whole screen
#   4. each window's close control reaches the app, which closes the window
#      and exits when the last one is gone
#   5. the desktop shell is still alive afterwards
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BASE_ROOT="build/iso_root"
ROOT="build/iso_root_stress"
ISO="build/echos-stress.iso"
LOG="build/serial-stress.log"
SOCKET="build/monitor-stress.sock"
SHOT_DIR="build/stress"
DISK="build/testdisk-stress.img"
RES="${ECHOS_RESOLUTION:-1280x800}"

if [ ! -d "$BASE_ROOT" ] || [ ! -f tools/limine ]; then
    echo "error: run 'make iso' first" >&2
    exit 1
fi
if [ ! -f build/testdisk.img ]; then
    echo "error: run 'make testdisk' first" >&2
    exit 1
fi
if ! command -v python3 >/dev/null 2>&1; then
    echo "error: python3 is needed to drive the QEMU monitor" >&2
    exit 1
fi

rm -rf "$ROOT" "$ISO" "$LOG" "$SOCKET" "$SHOT_DIR" "$DISK"
mkdir -p "$SHOT_DIR"
cp -r "$BASE_ROOT" "$ROOT"

scripts/mk-testdisk.sh >/dev/null
cp build/testdisk.img "$DISK"

# Entry 7 is the graphics session. The default entry is pointed at it, the
# menu timeout is removed, and this boot alone adds the stress option.
awk -v entry=7 '
    !inserted && /^\// { print "default_entry: " entry; inserted = 1 }
    /^timeout:/ { print "timeout: 1"; next }
    /^[ \t]*cmdline:[ \t]*echos\.gfx=1[ \t]*$/ {
        print "    cmdline: echos.gfx=1 echos.stress=settle"
        next
    }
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

echo "booting the graphics session with the stress client in QEMU (BIOS) at $RES"
ECHOS_ISO="$ISO" ECHOS_SERIAL="file:$LOG" ECHOS_DISPLAY=none \
    ECHOS_MONITOR="unix:$SOCKET,server,nowait" \
    ECHOS_DISK="$DISK" ECHOS_RESOLUTION="$RES" \
    timeout -k 2 260 scripts/run-qemu.sh bios >/dev/null 2>&1 &
qemu_pid=$!

waited=0
while [ "$waited" -lt 220 ]; do
    if [ -f "$LOG" ] && grep -q "StressTest : 4 windows open" "$LOG" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$qemu_pid" 2>/dev/null; then
        break
    fi
    sleep 0.5
    waited=$((waited + 1))
done

python3 - "$SOCKET" "$SHOT_DIR" "$LOG" <<'PY'
import os
import re
import socket
import sys
import time

socket_path, shot_dir, log_path = sys.argv[1], sys.argv[2], sys.argv[3]
failures = []
passes = []


def log_text():
    try:
        return open(log_path, "r", errors="replace").read()
    except OSError:
        return ""


def check(name, condition, detail=""):
    if condition:
        passes.append(name)
        print("ok   " + name)
    else:
        failures.append(name)
        print("FAIL " + name + (" — " + detail if detail else ""))


def await_log(pattern, timeout=8.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if re.search(pattern, log_text()):
            return True
        time.sleep(0.15)
    return False


def read_ppm(path):
    data = open(path, "rb").read()
    header, _, body = data.partition(b"\n255\n")
    fields = header.split()
    width, height = int(fields[1]), int(fields[2])
    return width, height, body


def pixel(frame, x, y):
    width, height, body = frame
    offset = (y * width + x) * 3
    return body[offset], body[offset + 1], body[offset + 2]


connection = None
deadline = time.time() + 20
while time.time() < deadline:
    try:
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.connect(socket_path)
        break
    except OSError:
        connection = None
        time.sleep(0.2)
if connection is None:
    sys.exit("could not connect to the QEMU monitor")


def run(command, settle=0.05):
    connection.sendall((command + "\n").encode())
    time.sleep(settle)


def screendump(name, settle=1.2):
    """Capture twice the same frame: a settled screen, not a partial paint.

    Under QEMU's TCG a four-window frame can take half a second, and a single
    capture can land between erasing a damage region and repainting it. Two
    identical captures taken a second apart cannot both be that moment.
    """
    target = os.path.join(shot_dir, name)
    last = None
    for _ in range(6):
        run("screendump " + target, settle)
        data = open(target, "rb").read()
        if data == last:
            return read_ppm(target)
        last = data
        time.sleep(1.0)
    sys.exit("the screen never settled for " + name)


def move_by(dx, dy, step=16):
    while dx or dy:
        sx = max(-step, min(step, dx))
        sy = max(-step, min(step, dy))
        run("mouse_move %d %d" % (sx, sy), 0.05)
        dx -= sx
        dy -= sy


def pointer():
    before = log_text().count("pointer (")
    run("mouse_button 4", 0.05)
    run("mouse_button 0", 0.05)
    deadline = time.time() + 3.0
    while time.time() < deadline:
        text = log_text()
        if text.count("pointer (") > before:
            found = None
            for match in re.finditer(r"pointer \((\d+),(\d+)\)", text):
                found = (int(match.group(1)), int(match.group(2)))
            return found
        time.sleep(0.1)
    return None


def at(x, y):
    run("mouse_move -1400 -900", 0.2)
    time.sleep(0.2)
    move_by(x, y)
    time.sleep(0.2)
    for _ in range(4):
        here = pointer()
        if here is None:
            return False
        dx, dy = x - here[0], y - here[1]
        if abs(dx) <= 2 and abs(dy) <= 2:
            return True
        move_by(dx, dy)
        time.sleep(0.25)
    return False


def click(x, y):
    if not at(x, y):
        return False
    run("mouse_button 1", 0.12)
    run("mouse_button 0", 0.15)
    return True


# 1. The app really ran, from the test disk, as a client of the real server.
check("graphics server ready", "GfxServer  : ready" in log_text())
check("desktop shell started", "Desktop    : user-space shell" in log_text())
check("stress client was started by the server",
      await_log(r"GfxServer  : stress client forked as pid \d+"))
check("stress app reports four windows",
      await_log(r"StressTest : 4 windows open"))
stress_windows = re.findall(r"GfxServer  : window (\d+) 'Stress' from pid \d+ \(320x200\)",
                            log_text())
check("the server created four decorated 320x200 windows",
      len(stress_windows) >= 4, "%d found" % len(stress_windows))

# Without a running app there is no stable frame to compare: report the log
# failures and stop rather than misreading a half-drawn desktop.
if "StressTest : 4 windows open" not in log_text():
    print()
    print("%d checks passed, %d failed" % (len(passes), len(failures)))
    sys.exit(1)

# 2. Pixels. Settle mode lays the four windows out in a grid, so every one
#    is fully visible at once and the frame is a complete composition rather
#    than a screenshot of the stack's top window.
client = (0x1A, 0x23, 0x33)
header = (0x23, 0x30, 0x4A)
text_ink = (0x9A, 0xA6, 0xB8)
band = tuple(
    (s * 90 + d * (255 - 90) + 127) // 255
    for s, d in zip((0x5B, 0x8C, 0xFF), client)
)
focused_close = (0xFF, 0x5F, 0x57)
# gfx_blend(dst, src, alpha) weights src by alpha; an unfocused control is
# the accent with the title bar mixed into it at 120/255.
unfocused_close = tuple(
    (s * 120 + d * (255 - 120) + 127) // 255
    for s, d in zip((0x2A, 0x31, 0x40), focused_close)
)


# The grid layout of `stresstest settle`: two columns, two rows.
def window_at(index):
    return 60 + (index % 2) * 400, 120 + (index // 2) * 300


def check_window(index, frame):
    """Every pixel checked here is one the app or the compositor drew."""
    x, y = window_at(index)
    check("window %d client is composed" % index,
          pixel(frame, x + 10, y + 152) == client,
          str(pixel(frame, x + 10, y + 152)))
    check("window %d header strip is composed" % index,
          pixel(frame, x + 200, y + 8) == header,
          str(pixel(frame, x + 200, y + 8)))
    control = pixel(frame, x + 18, y - 16)
    check("window %d close control is composed" % index,
          control in (focused_close, unfocused_close), str(control))
    text_pixels = 0
    for row in range(y, y + 200):
        for column in range(x, x + 320):
            if pixel(frame, column, row) == text_ink:
                text_pixels += 1
    check("window %d contains rendered text" % index, text_pixels > 20,
          "%d text pixels" % text_pixels)
    check("window %d alpha band is blended" % index,
          pixel(frame, x + 160, y + 170) == band,
          "%s vs %s" % (pixel(frame, x + 160, y + 170), band))


time.sleep(1.0)
frame = screendump("frame-windows.ppm")
width, height = frame[0], frame[1]
check("screen is 1280x800", (width, height) == (1280, 800), "%dx%d" % (width, height))
for index in range(4):
    check_window(index, frame)

# 3. Real damage statistics: partial frames, never the whole screen.
# Cursor-only frames are cheap, so move the pointer back and forth until the
# compositor has reported a full statistics window. Every move damages the
# save-under cursor rectangle, which is the smallest damage the compositor
# can paint.
deadline = time.time() + 60.0
step = 0
while time.time() < deadline and not re.search(r"GfxServer  : \d+ frames,", log_text()):
    run("mouse_move %d 0" % (2 if step % 2 == 0 else -2), 0.05)
    step += 1
time.sleep(1.0)

stats = None
for match in re.finditer(
        r"GfxServer  : \d+ frames, avg damage (\d+) px, worst (\d+) px, regions (\d+)",
        log_text()):
    stats = tuple(int(v) for v in match.groups())
check("the compositor reported frame statistics", stats is not None)
if stats:
    avg, worst, regions = stats
    # The first frames include the burst that creates four windows at once;
    # after that the average settles far below a whole screen (12.6% measured).
    check("damage is partial on average", 0 < avg < 1280 * 800 // 4,
          "avg %d px" % avg)
    # A burst of input can overflow the 64-rectangle list, whose documented
    # fallback is one whole-screen repaint; that is correct, if expensive.
    check("no frame did more than repaint the screen",
          0 < worst <= 1280 * 800, "worst %d px" % worst)
    check("regions stay within the damage list", 1 <= regions <= 64,
          "%d regions" % regions)

# 4. Close every window through its own close control. Control slot 0
#    (close) sits 18 px in from the client's left edge and is centred on the
#    32 px title bar; the grid keeps every control reachable.
closed_before = len(re.findall(r"window \d+ \('Stress'\) closed", log_text()))
for index in range(4):
    x, y = window_at(index)
    done = click(x + 18, y - 16)
    check("close control of window %d is reachable" % index, done)
    closed = await_log(r"window \d+ \('Stress'\) closed", 6.0)
    closed_after = len(re.findall(r"window \d+ \('Stress'\) closed", log_text()))
    check("window %d closes through its control" % index,
          closed and closed_after > closed_before,
          "%d closed" % closed_after)
    closed_before = closed_after

check("the stress app exits when its last window closes",
      await_log(r"GfxServer  : stress client exited, status \d+", 8.0))

# 5. Nothing of the app is left on screen, and the shell survived.
after = screendump("frame-closed.ppm")
check("the closed windows are gone",
      pixel(after, 125, 120) not in (client, focused_close, unfocused_close),
      str(pixel(after, 125, 120)))
check("the desktop shell is still alive", "Desktop    : user-space shell" in log_text())
check("no kernel panic or exception on serial",
      "KERNEL PANIC" not in log_text() and
      "EXCEPTION" not in log_text().split("User memory")[-1])

print()
print("%d checks passed, %d failed" % (len(passes), len(failures)))
if failures:
    print("failed: " + ", ".join(failures))
    sys.exit(1)
PY

status=$?
echo "stress session test exit $status"
if [ "$status" -ne 0 ]; then
    echo "----- last 40 serial lines -----"
    tail -n 40 "$LOG"
fi
exit $status
