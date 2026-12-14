#!/bin/sh
# EchOS — build the FAT32 disk image used by the storage and user-mode tests.
#
# Creates a 64 MiB FAT32 volume containing:
#   /HELLO.TXT          a text file the storage test reads and verifies
#   /BIN/HELLO.ELF      the native programs, built from user/bin/ by
#   /BIN/ARGVTEST.ELF     scripts/build-user.sh -- real static ELF64 images,
#   /BIN/FILETEST.ELF     not blobs embedded in the kernel
#   /BIN/FAULTTEST.ELF
#   /BIN/PROCESS.ELF
#   /BIN/SPINNER.ELF
#   /BIN/NOTELF.TXT     a text file the loader must refuse
#   /BIN/BADTRUNC.ELF   an ELF header cut off after 32 bytes
#   /BIN/BADSEG.ELF     a valid header whose second segment points past EOF
#
# The broken executables are derived from HELLO.ELF at disk-build time, so they
# always match the format of the real programs. mtools comes from the same
# rootless toolchain prefix as QEMU and xorriso.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

size=${ECHOS_DISK_MIB:-64}
case "$size" in 64|128|256|512|1024|2048) ;; *) echo "Unsupported disk size in MiB" >&2; exit 1;; esac

IMAGE="build/testdisk.img"
if [ "${1:-}" = firefox-run ]; then IMAGE=build/firefox-run/live.img; fi
if [ "${1:-}" = live ]; then IMAGE="build/live.img"; fi
CONTENT="build/testdisk-hello.txt"
BIN="build/user/bin"
if [ "${1:-}" = firefox-run ]; then BIN=build/firefox-run/user/bin; fi
if [ "${1:-}" = web-test ]; then
    BIN=build/web-test/user/bin
    IMAGE=build/web-test/live.img
fi
PROGRAMS="HELLO ARGVTEST FILETEST FAULTTEST PROCESS SPINNER FORKTEST \
         WAITTEST EXECTEST PIPETEST SLEEPTEST PROCESSTEST DIRTEST \
         INPUTTEST ORPHANTEST MMAPTEST FPUTEST BADCALL STORAGETEST \
         PERSIST APPENDTEST SIGTEST SIGMASKTEST SIGCHILDTEST \
         PGROUPTEST SESSIONTEST TTYTEST JOBTEST PIPEJOBTEST \
         SIGNALSTRESS LOOPER SHELL TOUCH MKDIR RM CP MV \
         LSPCI IP PING NSLOOKUP NETSTAT UDPTEST \
         GFXSERVER DESKTOP STRESSTEST MONITOR FILES SETTINGS CALCULATOR \
         EDITOR TERMINAL BROWSER FETCH"

if ! command -v mformat >/dev/null 2>&1 ||
   ! command -v mcopy >/dev/null 2>&1; then
    echo "error: mtools (mformat/mcopy) not found — see scripts/bootstrap-toolchain.sh" >&2
    exit 1
fi

# Always rebuild: the disk image is a build product, and a stale image would
# test a program that no longer exists in the tree.
scripts/build-user.sh "${1:-}" >/dev/null

for program in $PROGRAMS; do
    if [ ! -s "$BIN/$program.ELF" ]; then
        echo "error: $BIN/$program.ELF was not built" >&2
        exit 1
    fi
done

mkdir -p build
rm -f "$IMAGE" "$CONTENT" build/testdisk-notelf.txt \
      build/testdisk-deep.txt build/testdisk-long.txt \
      build/testdisk-badtrunc.elf build/testdisk-badseg.elf

printf 'EchOS FAT32 read-only test\n' > "$CONTENT"

# A file that is not an executable at all. It is longer than an ELF64 header,
# so the size check cannot be what rejects it: the magic number must be.
printf 'This is a text file, not an ELF64 executable. It is long enough to be\
 a header, so only the magic number can give it away.\n' \
    > build/testdisk-notelf.txt

# A file that starts like an ELF64 and stops before the header ends. The magic,
# class, endianness and machine all look right; the size is what gives it away.
head -c 32 "$BIN/HELLO.ELF" > build/testdisk-badtrunc.elf

# A structurally valid ELF64 whose second PT_LOAD claims a file range past the
# end of the file. Nothing about the header is wrong, so only the per-segment
# range check can catch it -- which is exactly the check this fixture exists to
# exercise.
if ! command -v python3 >/dev/null 2>&1; then
    echo "error: python3 is needed to build the malformed-ELF fixtures" >&2
    exit 1
fi
python3 - "$BIN/HELLO.ELF" build/testdisk-badseg.elf <<'PY'
import struct
import sys

source, target = sys.argv[1], sys.argv[2]
data = bytearray(open(source, 'rb').read())

e_phoff = struct.unpack_from('<Q', data, 0x20)[0]
e_phentsize = struct.unpack_from('<H', data, 0x36)[0]
e_phnum = struct.unpack_from('<H', data, 0x38)[0]

# Last file-backed PT_LOAD: move its p_offset past the end of the file so
# p_offset + p_filesz no longer fits. Every other field, including the
# permissions and the address, stays exactly as the linker produced it, so only
# the per-segment range check can reject this file.
chosen = None
for index in range(e_phnum):
    at = e_phoff + index * e_phentsize
    p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz = struct.unpack_from(
        '<IIQQQQ', data, at)
    if p_type == 1 and p_filesz != 0 and p_offset + p_filesz <= len(data):
        chosen = at

if chosen is None:
    sys.exit('fixture error: HELLO.ELF has no file-backed PT_LOAD')

struct.pack_into('<Q', data, chosen + 8, len(data) + 0x1000)
open(target, 'wb').write(data)
PY

truncate -s "${size}M" "$IMAGE"

export MTOOLS_SKIP_CHECK=1
mformat -i "$IMAGE" -F -v ECHOS ::
mcopy -i "$IMAGE" "$CONTENT" ::HELLO.TXT
mcopy -i "$IMAGE" "$BIN/MANDEL.SO" ::MANDEL.SO

# Directory tree for the enumeration test: a nested path, an empty directory
# and a name that does not fit in 8.3 (so it can only be found through a real
# long-file-name entry).
printf 'Deep inside the test tree.\n' > build/testdisk-deep.txt
printf 'A long file name, stored as FAT32 long name entries.\n' \
    > build/testdisk-long.txt
mmd -i "$IMAGE" ::EMPTY
mmd -i "$IMAGE" ::LEVEL1
mmd -i "$IMAGE" ::LEVEL1/LEVEL2
mcopy -i "$IMAGE" build/testdisk-deep.txt ::LEVEL1/LEVEL2/DEEP.TXT
mcopy -i "$IMAGE" build/testdisk-long.txt ::LONG-FILENAME-DEMO.TXT
mcopy -i "$IMAGE" user/web/guide.htm ::WEB.HTM

mmd -i "$IMAGE" ::BIN
mcopy -i "$IMAGE" "$BIN/LD.SO" "$BIN/LINUX.PIE" "$BIN/FRACTAL.PIE" ::BIN/
mcopy -i "$IMAGE" build/testdisk-notelf.txt ::BIN/NOTELF.TXT
mcopy -i "$IMAGE" build/testdisk-badtrunc.elf ::BIN/BADTRUNC.ELF
mcopy -i "$IMAGE" build/testdisk-badseg.elf ::BIN/BADSEG.ELF
for program in $PROGRAMS; do
    mcopy -i "$IMAGE" "$BIN/$program.ELF" "::BIN/$program.ELF"
done

echo "built $IMAGE (${size} MiB FAT32, /HELLO.TXT, /BIN with $(ls "$BIN"/*.ELF | wc -l) programs)"
