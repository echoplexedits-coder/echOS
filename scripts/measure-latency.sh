#!/bin/sh
# EchOS — input-to-frame latency under the animating stress client.
#
# Boots the ring 3 graphics session (entry 7) with `echos.stress=1`: the
# native multi-window stress application runs in its normal mode, redrawing
# four 320x200 windows every five timer ticks (~50 ms). Mouse input is then
# injected through QEMU's PS/2 mouse and the graphics server reports, on
# serial, two waits per event: from the driver's arrival stamp to the server's
# receipt (queue wait), and from receipt to finishing the first frame that
# painted the event (latency to paint).
#
# The time source is the 100 Hz PIT (1 tick = 10 ms), and in QEMU's TCG the
# clock only advances when a timer interrupt fires. Values are therefore whole
# ticks; a 0 means "painted within the same tick" (under 10 ms), not a finer
# measurement. The server prints that caveat with every report.
#
# The companion measurement for the plain desktop is the `test-gfx` session,
# which also produces input-latency lines; both are read the same way:
#   grep "input latency" build/serial-gfx.log
#   grep "input queue wait" build/serial-gfx.log
#   grep "input latency" build/serial-latency.log
#   grep "input queue wait" build/serial-latency.log
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BASE_ROOT="build/iso_root"
ROOT="build/iso_root_latency"
ISO="build/echos-latency.iso"
LOG="build/serial-latency.log"
SOCKET="build/monitor-latency.sock"
DISK="build/testdisk-latency.img"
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

rm -rf "$ROOT" "$ISO" "$LOG" "$SOCKET" "$DISK"
cp -r "$BASE_ROOT" "$ROOT"
cp build/testdisk.img "$DISK"

awk -v entry=7 '
    !inserted && /^\// { print "default_entry: " entry; inserted = 1 }
    /^timeout:/ { print "timeout: 1"; next }
    /^[ \t]*cmdline:[ \t]*echos\.gfx=1[ \t]*$/ {
        print "    cmdline: echos.gfx=1 echos.stress=1"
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

echo "booting the animating stress client in QEMU (BIOS) at $RES"
ECHOS_ISO="$ISO" ECHOS_SERIAL="file:$LOG" ECHOS_DISPLAY=none \
    ECHOS_MONITOR="unix:$SOCKET,server,nowait" \
    ECHOS_DISK="$DISK" ECHOS_RESOLUTION="$RES" \
    timeout -k 2 220 scripts/run-qemu.sh bios >/dev/null 2>&1 &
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

python3 - "$SOCKET" "$LOG" <<'PY'
import os
import re
import socket
import sys
import time

socket_path, log_path = sys.argv[1], sys.argv[2]


def log_text():
    try:
        return open(log_path, "r", errors="replace").read()
    except OSError:
        return ""


if "StressTest : 4 windows open" not in log_text():
    sys.exit("the stress client never opened its windows")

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


def reports():
    return len(re.findall(r"GfxServer  : input latency:", log_text()))


# Move the pointer back and forth while the stress client animates. Each move
# that changes the cursor's damage is one measured event.
start = time.time()
step = 0
while time.time() - start < 60.0:
    run("mouse_move %d 0" % (2 if step % 2 == 0 else -2), 0.05)
    step += 1
    if step % 40 == 0 and reports() >= 3:
        break

time.sleep(1.5)
connection.close()
if reports() < 1:
    sys.exit("the graphics server reported no input-latency samples")
PY

echo
echo "----- input latency under the animating stress client -----"
grep "GfxServer  : input latency" "$LOG" | tail -5
echo "----- queue wait (driver arrival to graphics server receipt) -----"
grep "GfxServer  : input queue wait" "$LOG" | tail -5
echo "----- histograms, last report -----"
grep -E "GfxServer  : (latency|queue wait) ticks" "$LOG" | tail -16
grep "GfxServer  : latency note" "$LOG" | tail -1
echo "----- serial log: $LOG -----"
echo
echo "Reminder: 1 tick = 10 ms (100 Hz PIT). In QEMU TCG the clock advances"
echo "only on timer interrupts, so a 0 means 'same tick', not sub-millisecond."
