#!/bin/sh
# EchOS — build the native user programs.
#
# Every program is a real static ELF64 executable for x86_64, linked with
# user/user.ld at 0x400000 and with no libc: the only code that ends up in the
# image is the program plus the EchOS runtime in user/runtime/. The kernel
# loads these files from the FAT32 volume like any other executable; nothing
# here is embedded in the kernel image.
#
# Output: build/user/bin/<NAME>.ELF, one file per source in user/bin/.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

CC="${CC:-cc}"
LD="${LD:-ld}"
OUT="build/user"
if [ "${1:-}" = firefox-run ]; then OUT="build/firefox-run/user"; fi
if [ "${1:-}" = web-test ]; then OUT="build/web-test/user"; fi
BIN="$OUT/bin"

# Freestanding, static, position-dependent (ET_EXEC), no red zone: an
# interrupt taken in ring 3 lands on the same stack, so user code must not keep
# live data below rsp.
#
# The kernel now enables SSE and saves a full FXSAVE area per thread, but
# general user programs keep -mgeneral-regs-only: it keeps their ABI to the
# general-purpose registers and means they still run on a CPU where the kernel
# detected no SSE support and left floating point disabled. Programs that want
# floating point are built with CFLAGS_FP and must accept that requirement.
CFLAGS_COMMON="-std=c17 -O2 -g -Wall -Wextra \
        -ffreestanding -fno-builtin -fno-stack-protector \
        -fno-pic -no-pie -mno-red-zone -mcmodel=small \
        -fno-asynchronous-unwind-tables -fno-unwind-tables \
        -nostdinc -isystem $("$CC" -print-file-name=include) \
        -Iuser/include -Iinclude"
CFLAGS="$CFLAGS_COMMON -mgeneral-regs-only"

# The one program allowed to use SSE. The kernel now saves and restores a full
# FXSAVE area per thread (kernel/arch/x86_64/fpu.c), so live XMM state and
# MXCSR are private to a process; fputest proves that from ring 3. Everything
# else stays general-registers-only, which keeps the rest of user space free of
# assumptions the kernel cannot honour on a CPU without SSE.
CFLAGS_FP="$CFLAGS_COMMON -msse2 -mfpmath=sse"

LDFLAGS="-nostdlib -static -no-pie -z noexecstack -z max-page-size=0x1000 \
         -T user/user.ld"

mkdir -p "$BIN" "$OUT/obj"
rm -f "$BIN"/*.ELF

sources="user/bin/hello.c \
         user/bin/spinner.c \
         user/bin/filetest.c \
         user/bin/argvtest.c \
         user/bin/faulttest.c \
         user/bin/process.c \
         user/bin/forktest.c \
         user/bin/waittest.c \
         user/bin/exectest.c \
         user/bin/pipetest.c \
         user/bin/sleeptest.c \
         user/bin/processtest.c \
         user/bin/dirtest.c \
         user/bin/inputtest.c \
         user/bin/orphantest.c \
         user/bin/mmaptest.c \
         user/bin/fputest.c \
         user/bin/badcall.c \
         user/bin/storagetest.c \
         user/bin/persist.c \
         user/bin/appendtest.c \
         user/bin/sigtest.c \
         user/bin/sigmasktest.c \
         user/bin/sigchildtest.c \
         user/bin/pgrouptest.c \
         user/bin/sessiontest.c \
         user/bin/ttytest.c \
         user/bin/jobtest.c \
         user/bin/pipejobtest.c \
         user/bin/signalstress.c \
         user/bin/looper.c \
         user/bin/touch.c \
         user/bin/mkdir.c \
         user/bin/rm.c \
         user/bin/cp.c \
         user/bin/mv.c \
         user/bin/shell.c \
         user/bin/lspci.c \
         user/bin/echopkg.c \
         user/bin/ip.c \
         user/bin/netstat.c \
         user/bin/ping.c \
         user/bin/nslookup.c \
         user/bin/udptest.c \
         user/bin/gfxserver.c \
         user/bin/desktop.c \
         user/bin/monitor.c \
         user/bin/stresstest.c \
         user/bin/files.c \
         user/bin/settings.c \
         user/bin/calculator.c \
         user/bin/editor.c \
         user/bin/browser.c \
         user/bin/terminal.c"

# Link the toolkit and its font atlas only into the graphics programs.
# Console utilities do not need a copy of the shared desktop resources.
runtime="user/runtime/crt0.S \
         user/runtime/syscall.S \
         user/runtime/start.c \
         user/runtime/unistd.c \
         user/runtime/io.c \
         user/runtime/string.c"
gui="user/lib/ui-font.S \
         user/lib/icons.c \
         user/lib/type.c \
         user/lib/surface.c \
         user/lib/damage.c \
         user/lib/latency.c \
         user/lib/wallpaper.c \
         user/lib/gui.c"

objects=""
gui_objects=""
for source in $runtime $gui; do
    object="$OUT/obj/$(basename "$source" | sed 's/\.[cS]$/.o/')"
    case "$source" in
        *.S) "$CC" $CFLAGS -c "$source" -o "$object" ;;
        *)   "$CC" $CFLAGS -c "$source" -o "$object" ;;
    esac
    case "$source" in
        user/lib/*) gui_objects="$gui_objects $object" ;;
        *) objects="$objects $object" ;;
    esac
done

for source in $sources; do
    name=$(basename "$source" .c | tr '[:lower:]' '[:upper:]')
    object="$OUT/obj/$name.o"
    case "$source" in
        user/bin/fputest.c) "$CC" $CFLAGS_FP -c "$source" -o "$object" ;;
        *)                  "$CC" $CFLAGS -c "$source" -o "$object" ;;
    esac
    case "$name" in
        BROWSER)
            "$CC" $CFLAGS -c user/web/page.c -o "$OUT/obj/page.o"
            "$CC" $CFLAGS -c user/web/start.c -o "$OUT/obj/web-start.o"
            "$CC" $CFLAGS -c user/web/font.S -o "$OUT/obj/webfont.o"
            "$CC" -O2 -ffreestanding -fno-stack-protector -fno-pie -mno-red-zone \
                -ffunction-sections -fdata-sections -fno-math-errno -DNDEBUG \
                -Iuser/include -Iinclude -Ithird_party -c user/web/raster.c -o "$OUT/obj/raster.o"
            extra="$gui_objects $OUT/obj/page.o $OUT/obj/web-start.o $OUT/obj/webfont.o $OUT/obj/raster.o --gc-sections" ;;
        GFXSERVER|DESKTOP|MONITOR|STRESSTEST|FILES|SETTINGS|CALCULATOR|EDITOR|TERMINAL)
            extra="$gui_objects" ;;
        *) extra="" ;;
    esac
    # shellcheck disable=SC2086
    "$LD" $LDFLAGS -o "$BIN/$name.ELF" "$object" $objects $extra
    printf 'built %s (%s bytes)\n' "$BIN/$name.ELF" "$(wc -c < "$BIN/$name.ELF")"
done

# Every image must be a static ET_EXEC ELF64 for x86_64 with a PT_LOAD that
# covers its entry point. This is a build-time guard against a toolchain change
# silently producing something the kernel would have to reject at boot.
for image in "$BIN"/*.ELF; do
    info=$(readelf -h -l "$image")
    case "$info" in
        *"Type:"*"EXEC"*) ;;
        *) echo "error: $image is not ET_EXEC" >&2; exit 1 ;;
    esac
    case "$info" in
        *"Machine:"*"X86-64"*) ;;
        *) echo "error: $image is not x86_64" >&2; exit 1 ;;
    esac
    case "$info" in
        *"INTERP"*) echo "error: $image has an interpreter (not static)" >&2; exit 1 ;;
    esac
done

echo "built $(ls "$BIN"/*.ELF | wc -l) user programs in $BIN"

"$CC" $CFLAGS -fPIC -c user/modules/mandel.c -o "$OUT/obj/mandel.o"
"$LD" -shared --hash-style=sysv -z noexecstack -z max-page-size=4096 \
    -o "$BIN/MANDEL.SO" "$OUT/obj/mandel.o"

# Build a self-contained interpreter and a Linux ABI client of MANDEL.SO.
interp_objects=""
for src in user/runtime/interp.S user/runtime/interp.c user/runtime/syscall.S \
           user/runtime/unistd.c user/runtime/string.c user/lib/module.c; do
    obj="$OUT/obj/ld-$(basename "$src").o"
    "$CC" $CFLAGS -fPIC -ffunction-sections -fdata-sections -c "$src" -o "$obj"
    interp_objects="$interp_objects $obj"
done
"$LD" -shared -Bsymbolic --gc-sections -e _start -z noexecstack -z max-page-size=4096 \
    -o "$BIN/LD.SO" $interp_objects
if readelf -r "$BIN/LD.SO" | grep -q R_X86_64; then
    echo "error: LD.SO requires self-relocation" >&2
    exit 1
fi
"$CC" -c user/modules/linux-demo.S -o "$OUT/obj/linux-demo.o"
"$LD" -pie --dynamic-linker /lib64/ld-linux-x86-64.so.2 -z noexecstack \
    -o "$BIN/LINUX.PIE" "$OUT/obj/linux-demo.o" -L"$BIN" -l:MANDEL.SO

# The desktop client imports render_row and the syscall probes at startup.
pie_objects=""
for src in $runtime $gui user/lib/threads.c user/lib/fiber.S user/bin/fractal.c; do
    obj="$OUT/obj/pie-$(basename "$src").o"
    "$CC" $CFLAGS -fPIE -ffunction-sections -fdata-sections -c "$src" -o "$obj"
    pie_objects="$pie_objects $obj"
done
"$LD" -pie --gc-sections --dynamic-linker /lib64/ld-linux-x86-64.so.2 \
    -z noexecstack -o "$BIN/FRACTAL.PIE" $pie_objects -L"$BIN" -l:MANDEL.SO

scripts/build-tls.sh
tlsflags=""
if [ "${1:-}" = web-test ]; then
    python3 scripts/web-roots.py "$ECHOS_WEB_TEST_CA" > "$OUT/test-root.inc"
    tlsflags="-DWEB_TEST -I$OUT"
fi
"$CC" $CFLAGS -Ibuild/bearssl/inc -Iuser/web/freestanding $tlsflags -c user/web/fetch.c -o "$OUT/obj/fetch.o"
"$LD" $LDFLAGS --gc-sections -o "$BIN/FETCH.ELF" "$OUT/obj/fetch.o" $objects build/bearssl/lib.a
