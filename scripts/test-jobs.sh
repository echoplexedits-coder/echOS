#!/bin/sh
# EchOS — shell job control (Milestone 18).
#
# Boots the interactive shell and drives a real job-control session through the
# QEMU monitor: a background job, `jobs`, `fg` with ^C, a stopped job with ^Z,
# `bg`, and a pipeline run as one background job. Every marker is produced by
# the guest's own output (the shell or the kernel's signal log).
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BASE_ROOT="build/iso_root"
ROOT="build/iso_root_jobs"
ISO="build/echos-jobs.iso"
LOG="build/serial-jobs.log"
SOCKET="build/monitor-jobs.sock"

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
    if [ -f "$LOG" ] && grep -q "echos:/> " "$LOG" 2>/dev/null; then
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
# 1. A background job is created, numbered and listed.
command("looper &", "[1]", "background job gets a job number")
command("jobs", "Running", "jobs reports the running job")

# 2. Foregrounding it and typing ^C kills the whole group with SIGINT.
send("fg %1\n")
time.sleep(1.0)
before = occurrences("killed by SIGINT")
ctrl("c")
require(wait_for("killed by SIGINT", 30, after=before),
        "^C during fg kills the job with SIGINT")
command("jobs", "no jobs", "the killed job is gone")

# 3. A stopped job can be listed, continued in the background and killed.
command("looper &", "[1]", "second background job")
send("fg %1\n")
time.sleep(1.0)
before = occurrences("Stopped")
ctrl("z")
require(wait_for("Stopped", 30, after=before), "^Z stops the foreground job")
command("jobs", "Stopped", "jobs reports the stopped job")
command("bg %1", "&", "bg continues the job in the background")
command("jobs", "Running", "the job is running again")
send("fg %1\n")
time.sleep(1.0)
before = occurrences("killed by SIGINT")
ctrl("c")
require(wait_for("killed by SIGINT", 30, after=before),
        "the continued job can still be killed")
command("jobs", "no jobs", "no jobs are left behind")

# 4. A pipeline is one job, and it works in the background.
command("echo piped | cat &", "[1]", "a pipeline becomes one background job")
time.sleep(1.0)
command("jobs", "Done", "the finished pipeline is reported as done")
PY

status=$?
if [ "$status" -ne 0 ]; then
    echo "----- last 40 serial lines -----"
    tail -n 40 "$LOG"
    exit 1
fi
echo "shell job-control tests passed"
