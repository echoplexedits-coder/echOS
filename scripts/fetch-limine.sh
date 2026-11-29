#!/bin/sh
# EchOS — fetch the pinned Limine release and build its host tool.
#
# Limine is not vendored: the binary release is downloaded once, verified
# against the pinned SHA-256 and unpacked into boot/limine/ (BIOS/UEFI boot
# files) and tools/limine (host tool used to install the ISO boot record).
set -eu

LIMINE_VERSION="12.11.2"
LIMINE_SHA256="d799cc87cf633ee25911a6c521b57700c01046443e5bc63e7e58fd84f21f2d4f"
LIMINE_URL="https://github.com/limine-bootloader/limine/releases/download/v${LIMINE_VERSION}/limine-binary.tar.gz"

cd "$(dirname "$0")/.."

DEST_BOOT="boot/limine"
DEST_TOOL="tools"
DOWNLOAD_DIR="build/downloads"
ARCHIVE="$DOWNLOAD_DIR/limine-binary.tar.gz"
UNPACKED="$DOWNLOAD_DIR/limine-binary"

if [ -x "$DEST_TOOL/limine" ] && [ -f "$DEST_BOOT/limine-bios.sys" ] \
   && [ -f "$DEST_BOOT/BOOTX64.EFI" ]; then
    echo "Limine $LIMINE_VERSION already unpacked"
    exit 0
fi

mkdir -p "$DEST_BOOT" "$DEST_TOOL" "$DOWNLOAD_DIR"

if [ ! -f "$ARCHIVE" ]; then
    echo "downloading Limine $LIMINE_VERSION"
    curl -fsSL --retry 3 -o "$ARCHIVE" "$LIMINE_URL"
fi

printf '%s  %s\n' "$LIMINE_SHA256" "$ARCHIVE" | sha256sum -c - >/dev/null
echo "Limine archive checksum OK"

rm -rf "$UNPACKED"
tar -xzf "$ARCHIVE" -C "$DOWNLOAD_DIR"

cp "$UNPACKED/limine-bios.sys" \
   "$UNPACKED/limine-bios-cd.bin" \
   "$UNPACKED/limine-uefi-cd.bin" \
   "$DEST_BOOT/"
cp "$UNPACKED/BOOTX64.EFI" "$DEST_BOOT/BOOTX64.EFI"

# The official host tool is distributed as source (limine.c) with a tiny
# POSIX Makefile; building it only needs a host C compiler.
echo "building Limine host tool"
cc -std=c99 -O2 -D_FILE_OFFSET_BITS=64 "$UNPACKED/limine.c" -o "$DEST_TOOL/limine"

"$DEST_TOOL/limine" --version
echo "Limine $LIMINE_VERSION ready in $DEST_BOOT/"
