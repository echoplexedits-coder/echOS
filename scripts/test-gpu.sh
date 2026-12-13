#!/bin/sh
# EchOS — GPU discovery and software-fallback test.
#
# Boots the BIOS path twice:
#   1. with no GPU device   -> software fallback must be reported
#   2. with virtio-gpu-pci  -> VirtIO-GPU must be detected and present OK
# Checks the kernel serial log for the relevant markers. No monitor driving.
set -u

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

TIMEOUT="${ECHOS_GPU_TEST_TIMEOUT:-90}"
status=0

run_one() {
    # $1 = label, $2 = "gpu" or "nogpu"
    label="$1"; mode="$2"
    log="build/serial-gpu-$mode.log"
    rm -f "$log"
    echo "=== $label ==="
    if [ "$mode" = "gpu" ]; then
        ECHOS_GPU=1 ECHOS_SERIAL="file:$log" ECHOS_DISPLAY=none \
            timeout -k 2 "$TIMEOUT" scripts/run-qemu.sh bios >/dev/null 2>&1 || true
    else
        ECHOS_SERIAL="file:$log" ECHOS_DISPLAY=none \
            timeout -k 2 "$TIMEOUT" scripts/run-qemu.sh bios >/dev/null 2>&1 || true
    fi
    if [ ! -s "$log" ]; then
        echo "FAIL: no serial output for $label"
        status=1
        return
    fi
    if grep -Fq "KERNEL PANIC" "$log"; then
        echo "FAIL: kernel panic in $label"
        status=1
    fi
}

check() {
    # $1 = log file, $2 = expected substring, $3 = description
    if grep -Fq -- "$2" "$1"; then
        printf '  ok    %s\n' "$3"
    else
        printf '  FAIL  missing (%s): %s\n' "$3" "$2"
        status=1
    fi
}

run_one "software-only boot" "nogpu"
check "build/serial-gpu-nogpu.log" "GPU         : no VirtIO-GPU device found" "no GPU detected"
check "build/serial-gpu-nogpu.log" "GPU         : software fallback active" "software fallback active"
check "build/serial-gpu-nogpu.log" "GPU selftest: no GPU, software fallback active" "software selftest"

run_one "VirtIO-GPU boot" "gpu"
check "build/serial-gpu-gpu.log" "GPU         : VirtIO-GPU detected and initialized (modern transport)" "VirtIO-GPU detected"
check "build/serial-gpu-gpu.log" "GPU         : accelerated backend active" "accelerated backend active"
check "build/serial-gpu-gpu.log" "GPU selftest: present OK" "present path OK"

check "build/serial-gpu-gpu.log" "GPU selftest: reset OK" "resource reset"
check "build/serial-gpu-gpu.log" "GPU selftest: recreate OK" "resource recreation"
echo
if [ "$status" -eq 0 ]; then
    echo "RESULT: GPU discovery and fallback tests passed"
else
    echo "RESULT: GPU tests FAILED"
fi
exit "$status"
