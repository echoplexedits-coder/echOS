#!/bin/sh
# Debian bearssl_0.6+dfsg.1.orig.tar.xz, freestanding software crypto.
set -eu
cd "$(dirname "$0")/.."
archive=third_party/bearssl-0.6.tar.xz
dir=build/bearssl
if [ -f "$dir/lib.a" ] && [ "$dir/lib.a" -nt "$archive" ] && [ "$dir/lib.a" -nt "$0" ]; then exit 0; fi
echo "102a625bd8f6155260867a50c508df8d8c3f796985dd744df1a68e5cd1a79004  $archive" | sha256sum -c -
mkdir -p "$dir/obj"
tar xf "$archive" -C "$dir" --strip-components=1
cd "$dir"
find src -name '*.c' | xargs -P4 -n1 sh -c '
    "${CC:-cc}" -O2 -ffreestanding -fno-stack-protector -fno-pie -mno-red-zone \
        -mgeneral-regs-only -ffunction-sections -fdata-sections -Isrc -Iinc \
        -DBR_RDRAND=0 -DBR_USE_URANDOM=0 -DBR_USE_UNIX_TIME=0 -DBR_AES_X86NI=0 \
        -DBR_SSE2=0 -c "$0" -o "obj/$(basename "$0").o"'
ar rcs lib.tmp obj/*.o
mv lib.tmp lib.a
