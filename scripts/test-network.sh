#!/bin/sh
# EchOS — Ethernet runtime test.
#
# Usage: scripts/test-network.sh [bios|uefi]
#
# Boots the ISO with a real emulated Ethernet device attached to QEMU
# user-mode networking, plus a host-side UDP/TCP echo service, and checks the
# kernel's own NETTEST report. The kernel drives the device; this script only
# asserts on what the kernel printed and on the host-side capture.
#
# Environment:
#   ECHOS_NIC      virtio-net-pci (default), e1000 or e1000-82545em
#   ECHOS_NET_TIMEOUT  seconds to let the boot run (default 240)
#   ECHOS_TOOLS        toolchain prefix (see scripts/toolenv.sh)
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

MODE="${1:-bios}"
NIC="${ECHOS_NIC:-virtio-net-pci}"
case "$NIC" in
    virtio-net-pci|e1000|e1000-82545em) ;;
    *) echo "unsupported ECHOS_NIC: $NIC" >&2; exit 1 ;;
esac
ISO="build/echos.iso"
LOG="build/net-serial-$MODE.log"
PCAP="build/net-$MODE.pcap"
SERVERS_LOG="build/net-servers.log"
TIMEOUT="${ECHOS_NET_TIMEOUT:-240}"

if [ ! -f "$ISO" ]; then
    echo "error: $ISO not found — run 'make iso' first" >&2
    exit 1
fi

scripts/mk-testdisk.sh >/dev/null

mkdir -p build
rm -f "$LOG" "$PCAP" "$SERVERS_LOG"

# The guest reaches 10.0.2.2 (the DHCP gateway) as the host's loopback, so the
# echo services listen there.
python3 scripts/net-echo-servers.py 2>"$SERVERS_LOG" &
SERVERS_PID=$!
trap 'kill "$SERVERS_PID" 2>/dev/null || true' EXIT INT TERM
sleep 1

if ! kill -0 "$SERVERS_PID" 2>/dev/null; then
    echo "FAIL: the host echo services could not start" >&2
    cat "$SERVERS_LOG" >&2
    exit 1
fi

QEMU_ARGS="-M q35 -m 512M -cdrom $ISO -boot d -serial file:$LOG -display none"
QEMU_ARGS="$QEMU_ARGS -drive file=build/testdisk.img,format=raw,if=none,id=echosdisk"
QEMU_ARGS="$QEMU_ARGS -device ide-hd,drive=echosdisk"
QEMU_ARGS="$QEMU_ARGS -netdev user,id=n0 -device $NIC,netdev=n0"
QEMU_ARGS="$QEMU_ARGS -object filter-dump,id=f1,netdev=n0,file=$PCAP"

if [ -f "$ECHOS_TOOLS/share/qemu/bios-256k.bin" ]; then
    QEMU_ARGS="$QEMU_ARGS -L $ECHOS_TOOLS/share/qemu"
fi

if [ "$MODE" = "uefi" ]; then
    OVMF_CODE="$ECHOS_TOOLS/usr/share/OVMF/OVMF_CODE_4M.fd"
    OVMF_VARS="$ECHOS_TOOLS/usr/share/OVMF/OVMF_VARS_4M.fd"
    if [ ! -f "$OVMF_CODE" ] || [ ! -f "$OVMF_VARS" ]; then
        echo "error: OVMF firmware not found" >&2
        exit 1
    fi
    cp "$OVMF_VARS" build/OVMF_VARS.fd
    QEMU_ARGS="$QEMU_ARGS -drive if=pflash,format=raw,unit=0,readonly=on,file=$OVMF_CODE"
    QEMU_ARGS="$QEMU_ARGS -drive if=pflash,format=raw,unit=1,file=build/OVMF_VARS.fd"
fi

echo "booting $MODE with $NIC on QEMU user networking (up to ${TIMEOUT}s)"
# shellcheck disable=SC2086
timeout -k 2 "$TIMEOUT" qemu-system-x86_64 $QEMU_ARGS >/dev/null 2>&1 || true

if [ ! -s "$LOG" ]; then
    echo "FAIL: no serial output (see scripts/run-qemu.sh for a manual run)"
    exit 1
fi

plain=$(tr -d '\r' < "$LOG")
fail=0

# Each stage must print its own PASS; a BLOCKED or FAIL line for the same stage
# must not satisfy the assertion, so the patterns are anchored regexes.
require_ere() {
    label="$1"
    pattern="$2"
    if printf '%s\n' "$plain" | grep -Eq -- "$pattern"; then
        printf '  ok    %s\n' "$label"
    else
        printf '  FAIL  %s (missing: %s)\n' "$label" "$pattern"
        fail=1
    fi
}

case "$NIC" in
    virtio-net-pci) require_ere "VirtIO-net initialised" "VirtIO-net: legacy device at I/O" ;;
    e1000) require_ere "82540EM initialised" "^E1000 +: Intel 8086:100e" ;;
    e1000-82545em) require_ere "82545EM initialised" "^E1000 +: Intel 8086:100f" ;;
esac
require_ere "driver reports a burst of RX descriptors" "descriptors resident, MAC"
require_ere "DHCP acquired a real lease" "^DHCP  +: bound"
require_ere "ARP resolved the gateway" "^NETTEST +: arp .* PASS$"
require_ere "ARP cache answered after resolution" "^NETTEST +: arp-cache .* PASS$"
require_ere "ICMP echo replies from the gateway" "^NETTEST +: icmp echo replies .* PASS$"
require_ere "UDP datagram echoed by the host service" "^NETTEST +: udp .* PASS$"
require_ere "TCP handshake reached ESTABLISHED" "^NETTEST +: tcp .* ESTABLISHED PASS$"
require_ere "TCP request was acknowledged" "^NETTEST +: tcp-send .* PASS$"
require_ere "TCP echo was received" "^NETTEST +: tcp-recv .* PASS$"
require_ere "TCP close was acknowledged" "^NETTEST +: tcp-close .* PASS$"
require_ere "an unowned address did not resolve" "^NETTEST +: arp-timeout .* PASS$"

# A BLOCKED DNS stage is an environment limitation (no upstream resolver), not
# a kernel failure: report which one it was instead of hiding it.
if printf '%s\n' "$plain" | grep -Fq "NETTEST     : dns example.com -> "; then
    echo "  ok    DNS resolved a real name through the DHCP server"
elif printf '%s\n' "$plain" | grep -Fq "NETTEST     : dns example.com BLOCKED"; then
    echo "  BLOCKED  DNS: no upstream reply received within one second"
else
    echo "  FAIL  DNS: no verdict printed"
    fail=1
fi

# Every stage that ran must not have failed.
if printf '%s\n' "$plain" | grep -E '^NETTEST .*FAIL' >/dev/null; then
    echo "  FAIL  a NETTEST stage reported FAIL:"
    printf '%s\n' "$plain" | grep -E '^NETTEST .*FAIL' | sed 's/^/        /'
    fail=1
fi

if printf '%s\n' "$plain" | grep -Fq "KERNEL PANIC"; then
    echo "  FAIL  kernel panic during the network test"
    fail=1
fi

# The host side must have seen the same traffic; this is the independent
# confirmation that packets really left and entered the virtual machine.
udp_seen=$(grep -c '^SERVICE udp ' "$SERVERS_LOG" 2>/dev/null || true)
tcp_seen=$(grep -c '^SERVICE tcp ' "$SERVERS_LOG" 2>/dev/null || true)
if [ "${udp_seen:-0}" -ge 1 ]; then
    echo "  ok    host UDP echo service received the guest's datagram"
else
    echo "  FAIL  host UDP echo service saw nothing"
    fail=1
fi
if [ "${tcp_seen:-0}" -ge 1 ]; then
    echo "  ok    host TCP echo service received the guest's connection"
else
    echo "  FAIL  host TCP echo service saw nothing"
    fail=1
fi

frames=$(python3 - "$PCAP" <<'PY'
import struct, sys
try:
    data = open(sys.argv[1], 'rb').read()
except OSError:
    print(0); raise SystemExit
off, count = 24, 0
while off + 16 <= len(data):
    _, _, incl, _ = struct.unpack('<IIII', data[off:off+16])
    off += 16 + incl
    count += 1
print(count)
PY
)
if [ "${frames:-0}" -ge 6 ]; then
    echo "  ok    host capture recorded $frames frames (see $PCAP)"
else
    echo "  FAIL  host capture recorded only ${frames:-0} frames"
    fail=1
fi

if [ "$fail" -ne 0 ]; then
    echo "FAIL: $MODE network test (serial log: $LOG)"
    printf '%s\n' "$plain" | grep -E '^(NETTEST|DHCP|Net |VirtIO|E1000)' | sed 's/^/        /'
    exit 1
fi

echo "PASS: $MODE network test (serial log: $LOG, capture: $PCAP)"
printf '%s\n' "$plain" | grep -E '^NETTEST' | sed 's/^/        /'
