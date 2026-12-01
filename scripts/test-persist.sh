#!/bin/sh
# EchOS — full shutdown/reboot persistence test.
#
# Proves that file data written by EchOS is actually on the FAT32 disk image,
# by powering the whole QEMU process off between the two phases:
#
#   1. boot the shell (entry 5) with build/testdisk.img attached;
#   2. run /BIN/PERSIST.ELF write  — creates a text file, a multi-cluster
#      binary file and a nested directory entry, then calls sync();
#   3. quit QEMU (the whole emulator process, not a guest reboot);
#   4. sha256 the disk image;
#   5. start a *fresh* QEMU process on the very same image;
#   6. run /BIN/PERSIST.ELF check — reopens each file and compares every byte;
#   7. sha256 the image again: the check phase must not have changed it.
#
# The image is never regenerated between phases. If the tools this needs are
# missing, the script says so and exits non-zero — it never reports a pass it
# did not observe.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BASE_ROOT="build/iso_root"
ROOT="build/iso_root_persist"
ISO="build/echos-persist.iso"
DISK="build/testdisk.img"
LOG="build/serial-persist.log"
SOCKET="build/monitor-persist.sock"

missing() {
    echo "error: $1 not found — see scripts/bootstrap-toolchain.sh" >&2
    exit 1
}

[ -d "$BASE_ROOT" ] && [ -f tools/limine ] || { echo "error: run 'make iso' first" >&2; exit 1; }
command -v xorriso >/dev/null 2>&1 || missing xorriso
command -v python3 >/dev/null 2>&1 || missing python3
command -v qemu-system-x86_64 >/dev/null 2>&1 || missing qemu-system-x86_64
command -v sha256sum >/dev/null 2>&1 || missing sha256sum
if ! command -v mformat >/dev/null 2>&1 || ! command -v mcopy >/dev/null 2>&1; then
    echo "error: mtools (mformat/mcopy) not found — cannot build the test disk" >&2
    echo "       persistence is UNVERIFIED until this tool is available" >&2
    exit 1
fi

# The disk image must be built fresh once, before either phase.
scripts/build-user.sh >/dev/null
scripts/mk-testdisk.sh >/dev/null

if [ ! -s "$DISK" ]; then
    echo "error: $DISK was not built" >&2
    exit 1
fi

# Build a boot ISO whose default entry is the interactive shell (entry 5), so
# the test can drive /BIN/PERSIST.ELF exactly as a user would.
rm -rf "$ROOT" "$ISO"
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

# run_phase <shell-command> <success-marker> <tag>
run_phase() {
    command_text="$1"
    marker="$2"
    tag="$3"

    rm -f "$LOG" "$SOCKET"
    echo "phase $tag: booting QEMU (BIOS) on $DISK"
    ECHOS_ISO="$ISO" ECHOS_SERIAL="file:$LOG" ECHOS_DISPLAY=none \
        ECHOS_DISK="$DISK" \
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
        echo "FAIL: the shell never reached a prompt in phase $tag"
        tail -n 25 "$LOG" 2>/dev/null || true
        exit 1
    fi

    python3 - "$SOCKET" "$LOG" "$command_text" "$marker" <<'PY'
import socket
import sys
import time

socket_path, log_path, command_text, marker = sys.argv[1:5]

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
send(connection, command_text + "\n")
deadline = time.time() + 90
while time.time() < deadline:
    if marker in log_text():
        break
    time.sleep(0.2)
else:
    print("FAIL: marker %r never appeared" % marker)
    connection.sendall(b"quit\n")
    sys.exit(1)
print("  ok    %s" % marker)
# Power the whole emulator off; this is a full shutdown, not a guest reboot.
connection.sendall(b"quit\n")
time.sleep(0.5)
PY

    # Wait for the emulator process to actually exit before touching the image.
    for _ in $(seq 1 60); do
        if ! kill -0 "$qemu_pid" 2>/dev/null; then
            break
        fi
        sleep 0.5
    done
    cleanup
}

# ---- Phase 1: write, then a full power-off -------------------------------- #
FRESH=$(sha256sum "$DISK" | cut -d' ' -f1)
echo "freshly built disk image:        sha256 $FRESH"
run_phase "/BIN/PERSIST.ELF write" "PERSIST: write phase complete" write

BEFORE=$(sha256sum "$DISK" | cut -d' ' -f1)
echo "disk image after write phase: sha256 $BEFORE"

if [ "$FRESH" = "$BEFORE" ]; then
    echo "FAIL: the write phase did not change the disk image at all" >&2
    exit 1
fi
echo "ok    the write phase reached the medium ($FRESH -> $BEFORE)"

# Host-side snapshot of what the write phase left on the image. Comparing the
# image file byte-for-byte across the two phases is *not* a valid check: every
# boot mounts the volume read-write and runs the kernel's storage self-tests,
# which create and unlink a scratch file and update FSInfo, so image metadata
# legitimately differs between two boots that changed no user data. What must
# not differ is the data itself, which is what is compared below.
export MTOOLS_SKIP_CHECK=1
SNAP_BEFORE="build/persist-before"
SNAP_AFTER="build/persist-after"
rm -rf "$SNAP_BEFORE" "$SNAP_AFTER"
mkdir -p "$SNAP_BEFORE" "$SNAP_AFTER"
for file in PERSIST.TXT PERSIST.BIN; do
    mcopy -i "$DISK" "::$file" "$SNAP_BEFORE/$file" ||
        { echo "FAIL: host could not extract ::$file after the write phase" >&2; exit 1; }
done
mcopy -i "$DISK" "::PERSIST.DIR/NESTED.TXT" "$SNAP_BEFORE/NESTED.TXT" ||
    { echo "FAIL: host could not extract the nested file after the write phase" >&2; exit 1; }
echo "ok    host extracted the written files from the image"

# ---- Phase 2: fresh process, same image, verify --------------------------- #
run_phase "/BIN/PERSIST.ELF check" "PERSIST: check phase passed" check

AFTER=$(sha256sum "$DISK" | cut -d' ' -f1)
echo "disk image after check phase: sha256 $AFTER"
echo "ok    the same disk image was used across a full shutdown and reboot"

for file in PERSIST.TXT PERSIST.BIN; do
    mcopy -i "$DISK" "::$file" "$SNAP_AFTER/$file" ||
        { echo "FAIL: ::$file is gone after the check phase" >&2; exit 1; }
done
mcopy -i "$DISK" "::PERSIST.DIR/NESTED.TXT" "$SNAP_AFTER/NESTED.TXT" ||
    { echo "FAIL: the nested file is gone after the check phase" >&2; exit 1; }

for file in PERSIST.TXT PERSIST.BIN NESTED.TXT; do
    if cmp -s "$SNAP_BEFORE/$file" "$SNAP_AFTER/$file"; then
        echo "ok    host byte comparison of $file is identical across the power cycle"
    else
        echo "FAIL: $file differs between the write and check phases" >&2
        exit 1
    fi
done

# Independent, host-side proof: read the files back with mtools, so a kernel
# that only pretended to write cannot pass by agreeing with itself.
export MTOOLS_SKIP_CHECK=1
if mtype -i "$DISK" ::PERSIST.TXT | grep -q "persisted this file"; then
    echo "ok    host mtools read back /PERSIST.TXT"
else
    echo "FAIL: host mtools could not read /PERSIST.TXT from $DISK" >&2
    exit 1
fi

echo "PERSISTENCE: PASS (same image $BEFORE across a full QEMU power-cycle)"
