#!/bin/sh
# EchOS — boot the ISO in QEMU.
#
# Usage: scripts/run-qemu.sh <bios|uefi>
#
# Environment:
#   ECHOS_NIC      virtio-net-pci (default), e1000 or e1000-82545em
#   ECHOS_SERIAL   QEMU serial backend (default: "mon:stdio")
#   ECHOS_DISPLAY  QEMU display backend (default: QEMU's own default)
#   ECHOS_RESOLUTION  initial screen size as WxH (default: 1280x800). The
#                  standard VGA device takes it as xres/yres properties, and
#                  the ring 3 desktop queries the framebuffer for its layout.
#   ECHOS_MEMORY   guest RAM (default: 512M)
#   ECHOS_TOOLS    optional local toolchain prefix
#   ECHOS_ISO      ISO image to boot (default: build/echos.iso)
#   ECHOS_MONITOR  explicit QEMU monitor backend, e.g. unix:PATH,server,nowait
#                  (used by scripts/test-input.sh to inject input)
#   ECHOS_DISK     SATA disk image to attach (default: build/testdisk.img
#                  when it exists; set to "none" to boot without a disk)
#   ECHOS_NET      when non-empty, attach an Ethernet NIC on QEMU user-mode
#                  networking (the guest sees 10.0.2.15/24 with gateway 10.0.2.2)
#   ECHOS_NET_CAPTURE  with ECHOS_NET, also dump the NIC's traffic to this file
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

MODE="${1:-bios}"
NIC="${ECHOS_NIC:-virtio-net-pci}"
case "$NIC" in
    virtio-net-pci|e1000|e1000-82545em) ;;
    *) echo "unsupported ECHOS_NIC: $NIC" >&2; exit 1 ;;
esac
ISO="${ECHOS_ISO:-build/echos.iso}"
SERIAL="${ECHOS_SERIAL:-mon:stdio}"
MEMORY="${ECHOS_MEMORY:-512M}"

if ! command -v qemu-system-x86_64 >/dev/null 2>&1; then
    echo "error: qemu-system-x86_64 not found — see scripts/bootstrap-toolchain.sh" >&2
    exit 1
fi
if [ ! -f "$ISO" ]; then
    echo "error: $ISO not found — run 'make iso' first" >&2
    exit 1
fi

RESOLUTION="${ECHOS_RESOLUTION:-1280x800}"
case "$RESOLUTION" in
    *x*)
        WIDTH="${RESOLUTION%x*}"
        HEIGHT="${RESOLUTION#*x}"
        case "$WIDTH$HEIGHT" in
            *[!0-9]*)
                echo "error: ECHOS_RESOLUTION must be two numbers, WxH" >&2
                exit 1 ;;
        esac ;;
    *)
        echo "error: ECHOS_RESOLUTION must be WxH, e.g. 1280x800" >&2
        exit 1 ;;
esac

set -- -cpu "${ECHOS_CPU:-qemu64,+rdrand}" -M q35 -m "$MEMORY" -cdrom "$ISO" -boot d -serial "$SERIAL"
# QEMU's standard VGA comes up at 1280 x 800 with a 32-bit framebuffer the
# kernel can hand to the graphics server. Asking for another size is a global
# property on the device, which only the non-default case needs: some initial
# modes come up 8-bit, which the graphics session refuses to share.
if [ "$RESOLUTION" != "1280x800" ]; then
    set -- "$@" -global VGA.xres="$WIDTH" -global VGA.yres="$HEIGHT"
fi

DISK="${ECHOS_DISK:-build/testdisk.img}"
if [ "$DISK" != "none" ] && [ -f "$DISK" ]; then
    set -- "$@" \
        -drive "file=$DISK,format=raw,if=none,id=echosdisk" \
        -device "ide-hd,drive=echosdisk"
fi

# Optional VirtIO-GPU device. ECHOS_GPU=1 attaches a virtio-gpu-pci so the
# kernel exercises the accelerated backend; a plain boot has none and stays on
# the software fallback.
if [ -n "${ECHOS_GPU:-}" ]; then
    set -- "$@" -device "virtio-gpu-pci"
fi

# Optional emulated NIC. The network tests set ECHOS_NET=1 so the kernel
# really sees a device; a plain boot has none and must stay unaffected.
if [ -n "${ECHOS_NET:-}" ]; then
    set -- "$@" -netdev "user,id=echosnet" \
        -device "$NIC,netdev=echosnet"
    if [ -n "${ECHOS_NET_CAPTURE:-}" ]; then
        set -- "$@" -object \
            "filter-dump,id=echosnet-dump,netdev=echosnet,file=$ECHOS_NET_CAPTURE"
    fi
else
    # QEMU would otherwise silently create its own default Ethernet adapter.
    set -- "$@" -nic none
fi

if [ -n "${ECHOS_MONITOR:-}" ]; then
    set -- "$@" -monitor "$ECHOS_MONITOR"
fi

if [ -n "${ECHOS_DISPLAY:-}" ]; then
    set -- "$@" -display "$ECHOS_DISPLAY"
fi

# Firmware/ROM search path for a rootless toolchain prefix.
if [ -f "$ECHOS_TOOLS/share/qemu/bios-256k.bin" ]; then
    set -- "$@" -L "$ECHOS_TOOLS/share/qemu"
fi

case "$MODE" in
    bios)
        exec qemu-system-x86_64 "$@"
        ;;
    uefi)
        OVMF_CODE="$ECHOS_TOOLS/usr/share/OVMF/OVMF_CODE_4M.fd"
        OVMF_VARS="$ECHOS_TOOLS/usr/share/OVMF/OVMF_VARS_4M.fd"
        if [ ! -f "$OVMF_CODE" ] || [ ! -f "$OVMF_VARS" ]; then
            echo "error: OVMF firmware not found under $ECHOS_TOOLS/usr/share/OVMF" >&2
            echo "       install the 'ovmf' package or run scripts/bootstrap-toolchain.sh" >&2
            exit 1
        fi
        mkdir -p build
        cp "$OVMF_VARS" build/OVMF_VARS.fd
        exec qemu-system-x86_64 "$@" \
            -drive if=pflash,format=raw,unit=0,readonly=on,file="$OVMF_CODE" \
            -drive if=pflash,format=raw,unit=1,file=build/OVMF_VARS.fd
        ;;
    *)
        echo "error: unknown mode '$MODE' (expected bios or uefi)" >&2
        exit 2
        ;;
esac
