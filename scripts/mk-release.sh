#!/bin/sh
# EchOS — build the release artifacts.
#
# The Makefile's `release` target and the README both expect
# `scripts/mk-release.sh`, which did not exist. It copies the ISO built by
# `make iso` into dist/ and writes SHA256SUMS in the repository root, so
# `sha256sum -c SHA256SUMS` verifies the published image from there.
set -eu

cd "$(dirname "$0")/.."

if [ ! -f build/echos.iso ]; then
    echo "error: build/echos.iso not found — run 'make iso' first" >&2
    exit 1
fi
if ! command -v sha256sum >/dev/null 2>&1; then
    echo "error: sha256sum not found" >&2
    exit 1
fi

mkdir -p dist
cp build/echos.iso dist/echos.iso

# The digest line names the file relative to the repository root, which is
# where `sha256sum -c SHA256SUMS` is run.
sha256sum dist/echos.iso > SHA256SUMS

echo "release: dist/echos.iso ($(wc -c < dist/echos.iso) bytes)"
cat SHA256SUMS
