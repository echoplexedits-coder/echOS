#!/bin/sh
# EchOS — run the writable-storage regression programs in a live shell.
#
# Boots entry 5 (the interactive shell) with build/testdisk.img attached and
# drives two real ring 3 programs through the QEMU monitor:
#
#   /BIN/STORAGETEST.ELF   create/write/read/append/truncate/long-name/rename/
#                          unlink/directory mutation, verifying exact bytes
#   /BIN/APPENDTEST.ELF    atomic O_APPEND across multiple descriptors opened
#                          before either wrote, verifying exact byte sequences
#
# The script fails if either program reports a FAIL line, so a program that
# prints "verified" while a check failed cannot pass.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BASE_ROOT="build/iso_root"
ROOT="build/iso_root_storage"
ISO="build/echos-storage.iso"
LOG="build/serial-storage.log"
SOCKET="build/monitor-storage.sock"

missing() {
    echo "error: $1 not found — see scripts/bootstrap-toolchain.sh" >&2
    exit 1
}

[ -d "$BASE_ROOT" ] && [ -f tools/limine ] || { echo "error: run 'make iso' first" >&2; exit 1; }
command -v xorriso >/dev/null 2>&1 || missing xorriso
command -v python3 >/dev/null 2>&1 || missing python3
command -v qemu-system-x86_64 >/dev/null 2>&1 || missing qemu-system-x86_64
if ! command -v mformat >/dev/null 2>&1 || ! command -v mcopy >/dev/null 2>&1; then
    echo "error: mtools (mformat/mcopy) not found — cannot build the test disk" >&2
    echo "       the storage suite is UNVERIFIED until this tool is available" >&2
    exit 1
fi

scripts/build-user.sh >/dev/null
scripts/mk-testdisk.sh >/dev/null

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
    # wall time under TCG, so this wait covers the whole run plus startup.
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
    echo "FAIL: the shell never reached a prompt"
    tail -n 25 "$LOG" 2>/dev/null || true
    exit 1
fi

python3 - "$SOCKET" "$LOG" <<'PY'
import socket
import sys
import time

socket_path, log_path = sys.argv[1:3]

def connect():
    deadline = time.time() + 10
    while time.time() < deadline:
        try:
            connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            connection.connect(socket_path)
            return connection
        except OSError:
            time.sleep(0.2)
    sys.exit("could not connect to the QEMU monitor")

def key_name(character):
    if character == "\n":
        return "ret"
    if character == " ":
        return "spc"
    if character.isdigit():
        return character
    if character.isalpha():
        lower = character.lower()
        return lower if character == lower else "shift-" + lower
    return {
        "/": "slash", ".": "dot", "-": "minus", "_": "shift-minus",
        ",": "comma", "=": "equal", ";": "semicolon", ":": "shift-semicolon",
        "'": "apostrophe", '"': "shift-apostrophe", "$": "shift-4",
        "|": "shift-backslash", "<": "shift-comma", "\\": "backslash",
        ">": "shift-dot",
    }.get(character)

def send(connection, text):
    for character in text:
        name = key_name(character)
        if name is None:
            sys.exit("no QEMU key name for %r" % character)
        connection.sendall(("sendkey %s\n" % name).encode())
        time.sleep(0.035)
    time.sleep(0.25)

def log_text():
    try:
        with open(log_path, "rb") as handle:
            return handle.read().decode("utf-8", "replace")
    except FileNotFoundError:
        return ""

connection = connect()
failures = []

def run(command_text, marker, description):
    before = log_text().count(marker)
    send(connection, command_text + "\n")
    deadline = time.time() + 120
    while time.time() < deadline:
        if log_text().count(marker) > before:
            print("  ok    %s" % description)
            return
        time.sleep(0.2)
    print("  FAIL  %s (no %r)" % (description, marker))
    failures.append(description)

run("/BIN/STORAGETEST.ELF", "STORAGE: writable filesystem verified from ring 3",
    "STORAGETEST completed every writable-filesystem check")
run("/BIN/APPENDTEST.ELF", "APPEND: atomic append verified from ring 3",
    "APPENDTEST completed every atomic-append check")

# A program that printed "verified" but also a FAIL line must not pass.
text = log_text()
for bad in ("STORAGE: FAIL", "APPEND: FAIL"):
    if bad in text:
        print("  FAIL  a program reported %r" % bad)
        failures.append(bad)

connection.sendall(b"quit\n")
time.sleep(0.3)
sys.exit(1 if failures else 0)
PY

status=$?
cleanup
if [ "$status" -ne 0 ]; then
    echo "STORAGE SUITE: FAIL"
    exit 1
fi
echo "STORAGE SUITE: PASS"
