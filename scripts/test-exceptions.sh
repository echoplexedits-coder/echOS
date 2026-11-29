#!/bin/sh
# EchOS — exception and unexpected-vector handler self-tests.
#
# Builds copies of the ISO whose Limine configuration auto-selects a self-test
# entry, so the normal image keeps a real panic path:
#
#   entry 2  cmdline: echos.selftest=exception
#            the kernel writes to an unmapped address on purpose; the test
#            passes only if the page-fault handler reports vector 14, CR2, the
#            error-code decode and then panics cleanly.
#   entry 3  cmdline: echos.selftest=vector48
#            the kernel executes `int $48`, a vector nothing is routed to; the
#            test passes only if it is reported as vector 48 and panics,
#            instead of being treated as the APIC's spurious vector.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BASE_ROOT="build/iso_root"

if [ ! -d "$BASE_ROOT" ] || [ ! -f tools/limine ]; then
    echo "error: run 'make iso' first" >&2
    exit 1
fi
if ! command -v xorriso >/dev/null 2>&1; then
    echo "error: xorriso not found — see scripts/bootstrap-toolchain.sh" >&2
    exit 1
fi

# run_case <entry-number> <base-name> <expected-list> <pass-message>
run_case() {
    entry="$1"
    name="$2"
    expected="$3"
    message="$4"

    root="build/iso_root_$name"
    iso="build/echos-$name.iso"
    log="build/serial-$name.log"

    rm -rf "$root"
    cp -r "$BASE_ROOT" "$root"

    # Global options must sit before the first menu entry.
    awk -v entry="$entry" '
        !inserted && /^\// { print "default_entry: " entry; inserted = 1 }
        /^timeout:/ { print "timeout: 1"; next }
        { print }
    ' "$BASE_ROOT/boot/limine.conf" > "$root/boot/limine.conf"

    rm -f "$iso"
    xorriso -as mkisofs \
        -R -r -J \
        -b boot/limine/limine-bios-cd.bin \
        -no-emul-boot -boot-load-size 4 -boot-info-table \
        --efi-boot boot/limine/limine-uefi-cd.bin \
        -efi-boot-part --efi-boot-image \
        --protective-msdos-label \
        "$root" -o "$iso" >/dev/null
    tools/limine bios-install "$iso" >/dev/null

    rm -f "$log"
    echo "booting $name entry $entry in QEMU (BIOS)"
    ECHOS_ISO="$iso" ECHOS_SERIAL="file:$log" ECHOS_DISPLAY=none \
        timeout -k 2 30 scripts/run-qemu.sh bios >/dev/null 2>&1 || true

    if [ ! -s "$log" ]; then
        echo "FAIL: $name produced no serial output"
        return 1
    fi

    fail=0
    while IFS= read -r line || [ -n "$line" ]; do
        case "$line" in
            ''|'#'*) continue ;;
        esac
        if grep -Fq -- "$line" "$log"; then
            printf '  ok    %s\n' "$line"
        else
            printf '  FAIL  missing: %s\n' "$line"
            fail=1
        fi
    done < "$expected"

    if grep -Fq "SELFTEST    : FAILED" "$log"; then
        echo "  FAIL  the self-test did not fault"
        fail=1
    fi

    if [ "$fail" -ne 0 ]; then
        echo "FAIL: $name (log: $log)"
        echo "----- last 30 serial lines -----"
        tail -n 30 "$log"
        return 1
    fi

    echo "PASS: $message (log: $log)"
    return 0
}

status=0
run_case 2 exceptions tests/expected/exceptions.txt \
    "page-fault handler reported and panicked cleanly" || status=1
echo
run_case 3 unexpected-vector tests/expected/unexpected-vector.txt \
    "unexpected vector 48 reported and panicked, not swallowed" || status=1

exit "$status"
