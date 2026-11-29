#!/bin/sh
# EchOS — PS/2 input test driven through the QEMU monitor.
#
# Boots the ISO with the `echos.selftest=input` entry (which turns on input
# tracing), waits for the kernel to idle, then injects real keyboard and
# mouse events through QEMU's monitor. This exercises the whole path:
# QEMU PS/2 device -> IRQ1/IRQ12 -> PIC -> IDT -> PS/2 driver -> event queue.
#
# The test fails if the injected key presses or the mouse click never appear
# in the serial log, if the kernel panics, or if the monitor cannot be driven.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BASE_ROOT="build/iso_root"
ROOT="build/iso_root_input"
ISO="build/echos-input.iso"
LOG="build/serial-input.log"
SOCKET="build/monitor-input.sock"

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

rm -rf "$ROOT" "$ISO" "$LOG" "$SOCKET"
cp -r "$BASE_ROOT" "$ROOT"

# Global options must sit before the first menu entry.
awk -v entry=4 '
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

echo "booting input entry 4 in QEMU (BIOS)"
ECHOS_ISO="$ISO" ECHOS_SERIAL="file:$LOG" ECHOS_DISPLAY=none \
    ECHOS_MONITOR="unix:$SOCKET,server,nowait" \
    timeout -k 2 45 scripts/run-qemu.sh bios >/dev/null 2>&1 &
qemu_pid=$!

# Wait for the kernel to finish booting and enter its idle loop.
waited=0
while [ "$waited" -lt 60 ]; do
    if [ -f "$LOG" ] && grep -q "Kernel idle" "$LOG" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$qemu_pid" 2>/dev/null; then
        break
    fi
    sleep 0.5
    waited=$((waited + 1))
done

if ! grep -q "Kernel idle" "$LOG" 2>/dev/null; then
    echo "FAIL: kernel never reached its idle loop"
    if [ -f "$LOG" ]; then
        echo "----- last 20 serial lines -----"
        tail -n 20 "$LOG"
    fi
    exit 1
fi

python3 - "$SOCKET" <<'PY'
import socket
import sys
import time

path = sys.argv[1]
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

for command in ("sendkey a", "sendkey shift-b", "mouse_move 30 -10",
                "mouse_button 1", "mouse_button 0"):
    connection.sendall((command + "\n").encode())
    time.sleep(0.4)
time.sleep(0.5)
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

require "SELFTEST    : input tracing enabled"
require "Input trace : key 'a' down"
require "Input trace : key 'B' down"

if grep -Eq "Input trace : mouse dx=.*buttons=0x1" "$LOG"; then
    echo "  ok    mouse click reported with left button down"
else
    echo "  FAIL  no mouse event with buttons=0x1"
    fail=1
fi
if grep -Eq "Input trace : mouse dx=.*buttons=0x0" "$LOG"; then
    echo "  ok    mouse button release reported"
else
    echo "  FAIL  no mouse event after the button release"
    fail=1
fi
if grep -Fq "KERNEL PANIC" "$LOG"; then
    echo "  FAIL  kernel panic reported on serial"
    fail=1
fi

if [ "$fail" -ne 0 ]; then
    echo "FAIL: PS/2 input test (serial log: $LOG)"
    echo "----- last 30 serial lines -----"
    tail -n 30 "$LOG"
    exit 1
fi

echo "PASS: PS/2 keyboard and mouse events arrived on IRQ1/IRQ12 (log: $LOG)"
