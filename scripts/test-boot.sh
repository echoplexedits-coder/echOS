#!/bin/sh
# EchOS — run the automated boot tests for both firmware paths.
set -u

cd "$(dirname "$0")/.."

status=0

echo "================ BIOS boot test ================"
scripts/boot-test.sh bios || status=1

echo
echo "================ UEFI boot test ================="
scripts/boot-test.sh uefi || status=1

echo
if [ "$status" -eq 0 ]; then
    echo "RESULT: both firmware paths booted EchOS"
else
    echo "RESULT: at least one firmware path failed (see logs in build/)"
fi

exit "$status"
