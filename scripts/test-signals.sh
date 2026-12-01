#!/bin/sh
# EchOS — signals, process groups, sessions and the terminal (Milestone 18).
#
# Boots entry 5 (the interactive shell) and runs each Milestone 18 test program
# as a real foreground job. Every program prints CHECK lines and a
# "TEST-END <name> checks=N failures=M" summary, and this script passes only
# when M is 0 for all of them -- booting is not the test.
#
# Not run automatically unless QEMU, xorriso and mtools are installed; see
# documentation/TESTING.md for the exact prerequisites.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BASE_ROOT="build/iso_root"
ROOT="build/iso_root_signals"
ISO="build/echos-signals.iso"
LOG="build/serial-signals.log"
SOCKET="build/monitor-signals.sock"

if [ ! -d "$BASE_ROOT" ] || [ ! -f tools/limine ]; then
    echo "error: run 'make iso' first" >&2
    exit 1
fi
if ! command -v xorriso >/dev/null 2>&1; then
    echo "error: xorriso not found — see scripts/bootstrap-toolchain.sh" >&2
    exit 1
fi
if ! command -v qemu-system-x86_64 >/dev/null 2>&1; then
    echo "error: qemu-system-x86_64 not found — see scripts/bootstrap-toolchain.sh" >&2
    exit 1
fi

rm -rf "$ROOT" "$ISO" "$LOG" "$SOCKET"
cp -r "$BASE_ROOT" "$ROOT"

# Entry 5 is the interactive-shell entry; Limine counts entries from 1.
awk -v entry=5 '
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
        kill -TERM -"$qemu_pid" 2>/dev/null || kill "$qemu_pid" 2>/dev/null || true
        wait "$qemu_pid" 2>/dev/null || true
        qemu_pid=""
    fi
}
trap cleanup EXIT INT TERM

echo "booting entry 5 (interactive shell) in QEMU (BIOS)"
ECHOS_ISO="$ISO" ECHOS_SERIAL="file:$LOG" ECHOS_DISPLAY=none \
    ECHOS_MONITOR="unix:$SOCKET,server,nowait" \
    setsid timeout -k 2 700 scripts/run-qemu.sh bios >/dev/null 2>&1 &
qemu_pid=$!

waited=0
# The boot self-tests run before the shell entry and take well over 90 s of
# wall time under TCG, so this wait covers the whole self-test run and startup.
while [ "$waited" -lt 660 ]; do
    if [ -f "$LOG" ] && grep -q "interactive session started" "$LOG" 2>/dev/null &&
       grep -q "echos:/> " "$LOG" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$qemu_pid" 2>/dev/null; then
        break
    fi
    sleep 0.5
    waited=$((waited + 1))
done

if ! grep -q "echos:/> " "$LOG" 2>/dev/null; then
    echo "FAIL: the interactive shell never printed a prompt"
    [ -f "$LOG" ] && tail -n 25 "$LOG"
    exit 1
fi

python3 scripts/shell_drive.py "$SOCKET" "$LOG" <<'PY'
run_test("sigtest", "SIGTEST")
run_test("sigmasktest", "SIGMASKTEST")
run_test("sigchildtest", "SIGCHILDTEST")
run_test("pgrouptest", "PGROUPTEST")
run_test("sessiontest", "SESSIONTEST")
run_test("ttytest", "TTYTEST")
run_test("jobtest", "JOBTEST")
run_test("pipejobtest", "PIPEJOBTEST")
run_test("signalstress", "SIGNALSTRESS")
PY

status=$?
if [ "$status" -ne 0 ]; then
    echo "----- last 40 serial lines -----"
    tail -n 40 "$LOG"
    exit 1
fi
echo "signal, process-group, session and terminal tests passed"
