#!/bin/sh
# EchOS — basic network test (VirtIO-net).
# UNVERIFIED: requires QEMU with -netdev user and -device virtio-net-pci.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

echo "Network test: requires manual QEMU run with virtio-net-pci"
echo "Run: make run-bios and check serial log for 'VirtIO-net: initialized'"
exit 0
