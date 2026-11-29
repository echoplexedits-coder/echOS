#!/bin/sh
# EchOS — install the tools needed to build and boot-test EchOS.
#
# The kernel build itself needs only a C compiler, GNU make and curl
# (scripts/fetch-limine.sh). QEMU and xorriso are needed to produce and test
# the ISO.
#
# On a machine where you have root, this simply installs the distribution
# packages. Without root it downloads the .deb files from the Ubuntu 24.04
# (noble) archive into a private prefix and extracts them there — that
# prefix is picked up automatically via scripts/toolenv.sh.
#
# Usage:
#   scripts/bootstrap-toolchain.sh
#   ECHOS_TOOLS=/path/to/prefix scripts/bootstrap-toolchain.sh
#
# The rootless path is verified on Ubuntu 24.04 x86_64 only.
set -eu

ECHOS_TOOLS="${ECHOS_TOOLS:-$HOME/.echos-tools}"
export ECHOS_TOOLS

PACKAGES="qemu-system-x86 qemu-system-common qemu-system-data seabios ipxe-qemu \
xorriso libisoburn1t64 libisofs6t64 libburn4t64 mtools ovmf \
libpixman-1-0 libpng16-16t64 libjpeg-turbo8 libjpeg8 libfdt1 libpmem1 libnuma1 \
libglib2.0-0t64 librdmacm1t64 libibverbs1 libslirp0 liburing2 libfuse3-3 \
libaio1t64 libcacard0 libusbredirparser1t64 libbrlapi0.8 libasound2t64 \
libasound2-data libpcsclite1 libnettle8t64 libhogweed6t64 libgnutls30t64 \
libseccomp2 libdaxctl1 libndctl6 libnl-3-200 libnl-route-3-200"

if [ "$(id -u)" = "0" ] && command -v apt-get >/dev/null 2>&1; then
    echo "installing build/test tools with apt (root)"
    apt-get update
    # shellcheck disable=SC2086
    apt-get install -y --no-install-recommends $PACKAGES
    echo "done: tools installed system-wide"
    exit 0
fi

if ! command -v apt-get >/dev/null 2>&1 || ! command -v dpkg-deb >/dev/null 2>&1; then
    echo "error: no root and no apt-get/dpkg-deb available." >&2
    echo "       Install qemu-system-x86, xorriso, mtools and OVMF with your" >&2
    echo "       package manager, then re-run the build." >&2
    exit 1
fi

APT_ROOT="${TMPDIR:-/tmp}/echos-aptroot"
DEB_DIR="${TMPDIR:-/tmp}/echos-debs"

echo "installing into a private prefix: $ECHOS_TOOLS"
mkdir -p "$ECHOS_TOOLS" "$APT_ROOT/etc/apt" "$APT_ROOT/state/lists/partial" \
         "$APT_ROOT/dpkg" "$DEB_DIR"
: > "$APT_ROOT/dpkg/status"

cat > "$APT_ROOT/etc/apt/sources.list" <<'EOF'
deb [trusted=yes] http://archive.ubuntu.com/ubuntu noble main universe
deb [trusted=yes] http://archive.ubuntu.com/ubuntu noble-updates main universe
EOF

APT_OPTS="-o Dir=$APT_ROOT
-o Dir::State::lists=$APT_ROOT/state/lists
-o Dir::State::status=$APT_ROOT/dpkg/status
-o Dir::Etc::sourcelist=$APT_ROOT/etc/apt/sources.list
-o Dir::Etc::sourceparts=/dev/null
-o APT::Get::List-Cleanup=0
-o Acquire::AllowInsecureRepositories=true
-o APT::Get::AllowUnauthenticated=true"

# shellcheck disable=SC2086
apt-get $APT_OPTS update

cd "$DEB_DIR"
# shellcheck disable=SC2086
apt-get $APT_OPTS download $PACKAGES

for deb in ./*.deb; do
    dpkg-deb -x "$deb" "$ECHOS_TOOLS"
done

# QEMU looks for BIOS/option ROMs in a single data directory (-L); collect
# the SeaBIOS, ipxe and QEMU ROMs into one.
mkdir -p "$ECHOS_TOOLS/share/qemu"
cp -n "$ECHOS_TOOLS"/usr/share/seabios/*.bin "$ECHOS_TOOLS/share/qemu/" 2>/dev/null || true
cp -n "$ECHOS_TOOLS"/usr/share/qemu/* "$ECHOS_TOOLS/share/qemu/" 2>/dev/null || true
cp -n "$ECHOS_TOOLS"/usr/share/ipxe/* "$ECHOS_TOOLS/share/qemu/" 2>/dev/null || true
cp -n "$ECHOS_TOOLS"/usr/lib/ipxe/qemu/* "$ECHOS_TOOLS/share/qemu/" 2>/dev/null || true

echo
echo
echo "checking the extracted tools:"
export PATH="$ECHOS_TOOLS/usr/bin:$PATH"
export LD_LIBRARY_PATH="$ECHOS_TOOLS/usr/lib/x86_64-linux-gnu:$ECHOS_TOOLS/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
qemu-system-x86_64 --version | head -n 1
xorriso --version | head -n 1
ls "$ECHOS_TOOLS/usr/share/OVMF/OVMF_CODE_4M.fd"

echo
echo "done. Build with:"
echo "  ECHOS_TOOLS=$ECHOS_TOOLS make iso"
echo "  ECHOS_TOOLS=$ECHOS_TOOLS make test"
