#!/bin/sh
# Local fixtures only. Never put this test ISO in downloads.
set -eu
cd "$(dirname "$0")/.."
. scripts/toolenv.sh
dir=build/firefox-test
mkdir -p "$dir"
cp "${1:?expected path to firefox-esr ELF}" "$dir/firefox"
cp "${2:-/lib64/ld-linux-x86-64.so.2}" "$dir/ld.so"
make -j4 BUILD_DIR="$dir" kernel tools
scripts/mkiso.sh firefox-test
[ -f build/testdisk.img ] || make testdisk
for mode in bios uefi; do
    log="$dir/$mode.log"
    : > "$log"
    cp build/testdisk.img "$dir/disk.img"
    ECHOS_DISPLAY=none ECHOS_SERIAL=file:"$log" ECHOS_DISK="$dir/disk.img" \
        ECHOS_ISO="$dir/echos.iso" scripts/run-qemu.sh "$mode" &
    pid=$!
    trap 'kill "$pid" 2>/dev/null || true' EXIT
    for i in $(seq 1 60); do
        grep -Eq 'ELF test +:|PANIC' "$log" && break
        kill -0 "$pid" 2>/dev/null || break
        sleep 1
    done
    kill "$pid" 2>/dev/null || true
    wait "$pid" || true
    trap - EXIT
    grep -E 'Firefox mapping:|ELF test +:|PANIC' "$log"
    grep -q 'Firefox mapping: PASS' "$log"
    grep -q 'ELF test ' "$log"
done
