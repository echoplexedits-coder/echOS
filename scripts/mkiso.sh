#!/bin/sh
# EchOS — build the hybrid BIOS + UEFI bootable ISO.
#
# Layout on the ISO:
#   /boot/limine.conf                 Limine configuration
#   /boot/echos.elf                   kernel (ELF64, Limine protocol)
#   /boot/limine/limine-bios.sys      BIOS stage 3
#   /boot/limine/limine-bios-cd.bin   El Torito BIOS boot image
#   /boot/limine/limine-uefi-cd.bin   El Torito UEFI boot image
#   /EFI/BOOT/BOOTX64.EFI             UEFI fallback loader
#
# Both firmware paths load exactly the same kernel from /boot/echos.elf.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BUILD_DIR="build"
if [ "${1:-}" = firefox-test ]; then BUILD_DIR=build/firefox-test; fi
if [ "${1:-}" = web-test ]; then BUILD_DIR=build/web-test; set -- live; fi
MODE="${1:-}"
if [ "$MODE" = firefox-run ] || [ "$MODE" = firefox-desktop ]; then
    BUILD_DIR=build/firefox-run
    set -- live
fi
ISO="$BUILD_DIR/echos.iso"
ISO_ROOT="$BUILD_DIR/iso_root"
KERNEL="$BUILD_DIR/echos.elf"
if [ "$BUILD_DIR" = build/web-test ] || [ "$BUILD_DIR" = build/firefox-run ]; then KERNEL=build/echos.elf; fi
if [ "${1:-}" = live ]; then
    ISO="$BUILD_DIR/echOS-Live.iso"
    ISO_ROOT="$BUILD_DIR/live_root"
fi

for file in "$KERNEL" boot/limine/limine-bios.sys boot/limine/limine-bios-cd.bin \
            boot/limine/limine-uefi-cd.bin boot/limine/BOOTX64.EFI tools/limine; do
    if [ ! -f "$file" ]; then
        echo "error: $file is missing — run 'make kernel tools' first" >&2
        exit 1
    fi
done

if ! command -v xorriso >/dev/null 2>&1; then
    echo "error: xorriso not found — see scripts/bootstrap-toolchain.sh" >&2
    exit 1
fi

rm -rf "$ISO_ROOT"
mkdir -p "$ISO_ROOT/boot/limine" "$ISO_ROOT/EFI/BOOT"

if [ "${1:-}" = live ]; then
    cp "$BUILD_DIR/live.img" "$ISO_ROOT/boot/live.img"
    cat > "$ISO_ROOT/boot/limine.conf" <<'CONF'
timeout: 1

/EchOS Live Desktop
    protocol: limine
    path: boot():/boot/echos.elf
    module_path: boot():/boot/live.img
    cmdline: echos.live=1 echos.gfx=1
CONF
    if [ "$MODE" = firefox-run ]; then
        ISO="$BUILD_DIR/runtime-test.iso"
        sed -i 's/echos.gfx=1/echos.gnutest=1/' "$ISO_ROOT/boot/limine.conf"
    fi
else
    cp boot/limine.conf "$ISO_ROOT/boot/limine.conf"
fi
cp "$KERNEL"                         "$ISO_ROOT/boot/echos.elf"
cp boot/limine/limine-bios.sys       "$ISO_ROOT/boot/limine/"
cp boot/limine/limine-bios-cd.bin    "$ISO_ROOT/boot/limine/"
cp boot/limine/limine-uefi-cd.bin    "$ISO_ROOT/boot/limine/"
cp boot/limine/BOOTX64.EFI           "$ISO_ROOT/EFI/BOOT/BOOTX64.EFI"

rm -f "$ISO"
xorriso -as mkisofs \
    -R -r -J \
    -b boot/limine/limine-bios-cd.bin \
    -no-emul-boot -boot-load-size 4 -boot-info-table \
    --efi-boot boot/limine/limine-uefi-cd.bin \
    -efi-boot-part --efi-boot-image \
    --protective-msdos-label \
    "$ISO_ROOT" -o "$ISO"

# Patch the BIOS boot record into the ISO's protective MBR.
tools/limine bios-install "$ISO" >/dev/null

# Verify both El Torito entries really are present before claiming success.
if ! xorriso -indev "$ISO" -report_el_torito plain 2>/dev/null \
        | grep -q "El Torito boot img"; then
    echo "error: El Torito boot entries missing from $ISO" >&2
    exit 1
fi

echo "built $ISO ($(wc -c < "$ISO") bytes, BIOS + UEFI)"
