#!/bin/sh
# EchOS — automated boot test for one firmware path.
#
# Usage: scripts/boot-test.sh <bios|uefi>
#
# Boots build/echos.iso in QEMU with the framebuffer disabled, captures the
# kernel's serial output and checks it against tests/expected/<mode>.txt.
# The kernel's required boot banner must appear verbatim.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

MODE="${1:-bios}"
ISO="build/echos.iso"
EXPECTED="tests/expected/$MODE.txt"
LOG="build/serial-$MODE.log"
case "$MODE" in
    bios) DEFAULT_TIMEOUT=240 ;;
    # OVMF spends far longer in firmware than SeaBIOS does before the kernel
    # starts, and the whole run to idle measures roughly 430 s under TCG. A
    # 180 s default silently truncated the log a whole milestone early, which
    # looked like a missing subsystem rather than a slow boot -- so the UEFI
    # budget is explicit and larger. Every assertion is identical for both
    # firmware paths; only the wall-clock allowance differs.
    uefi) DEFAULT_TIMEOUT=600 ;;
    *) echo "usage: $0 <bios|uefi>" >&2; exit 2 ;;
esac

# The Milestone 9 lifecycle suite, the Milestone 11 memory suite and the
# Milestone 14 shell edge cases keep the guest busy for minutes of wall time
# under TCG, so the default has to cover the whole run to idle.
TIMEOUT="${ECHOS_BOOT_TIMEOUT:-$DEFAULT_TIMEOUT}"

if [ ! -f "$ISO" ]; then
    echo "error: $ISO not found — run 'make iso' first" >&2
    exit 1
fi
if [ ! -f "$EXPECTED" ]; then
    echo "error: $EXPECTED not found" >&2
    exit 1
fi

# Every boot test runs with the FAT32 test disk attached.
scripts/mk-testdisk.sh >/dev/null

# Check against the actual ELF and FAT image, independent of the guest.
# Linker layout and the number of packaged apps vary between builds.
entry=$(LC_ALL=C readelf -h build/user/bin/SPINNER.ELF | awk '/Entry point address:/ {print $NF}')
test -n "$entry" || { echo "Missing SPINNER.ELF entry point" >&2; exit 1; }
spinner=$(printf '0x%016x' "$entry")
listing=$(mdir -b -i build/testdisk.img ::BIN/)
bin_count=$(printf '%s\n' "$listing" | wc -l)

mkdir -p build
rm -f "$LOG"

echo "booting $MODE in QEMU (up to ${TIMEOUT}s)"
ECHOS_SERIAL="file:$LOG" ECHOS_DISPLAY=none \
    timeout -k 2 "$TIMEOUT" scripts/run-qemu.sh "$MODE" >/dev/null 2>&1 &
pid=$!
trap 'kill "$pid" 2>/dev/null || true' EXIT
# These two markers end the boot suite. Preserve the full timeout for a
# slow guest while letting a finished run proceed directly to validation.
while kill -0 "$pid" 2>/dev/null; do
    if grep -Eq 'Kernel idle: scheduler complete, timer running\.|KERNEL PANIC' "$LOG" 2>/dev/null; then
        kill "$pid" 2>/dev/null || true
        break
    fi
    sleep 0.5
done
wait "$pid" || true
trap - EXIT

if [ ! -s "$LOG" ]; then
    echo "FAIL: $MODE boot produced no serial output"
    echo "      (QEMU log is empty; firmware ended before the kernel ran)"
    exit 1
fi

fail=0
check_line() {
    line=$1
    if grep -Fq -- "$line" "$LOG"; then
        printf '  ok    %s\n' "$line"
    else
        printf '  FAIL  missing: %s\n' "$line"
        fail=1
    fi
}

while IFS= read -r line || [ -n "$line" ]; do
    case "$line" in
        ''|'#'*) continue ;;
    esac
    check_line "$line"
done < "$EXPECTED"

check_line "Isolation   : 2 spaces, $spinner -> frames"
check_line "DIRTEST: /BIN has $bin_count entries"

if grep -Fq "KERNEL PANIC" "$LOG"; then
    echo "  FAIL  kernel panic reported on serial"
    fail=1
fi

# Numeric assertions: the PIT must actually have delivered IRQ0 (not just been
# programmed) and the frame allocator must still have memory after the VMM
# took its page tables. Extract the reported numbers and require a minimum.
check_minimum() {
    label="$1"
    value="$2"
    minimum="$3"

    if [ -z "$value" ]; then
        echo "  FAIL  $label not reported"
        fail=1
        return
    fi
    if [ "$value" -ge "$minimum" ] 2>/dev/null; then
        echo "  ok    $label = $value (>= $minimum)"
    else
        echo "  FAIL  $label = $value (expected >= $minimum)"
        fail=1
    fi
}

# Ordering assertion: line $1 must appear before line $2 in the log.
# Presence alone would not prove anything about a scheduler.
check_order() {
    first="$1"
    second="$2"

    first_line=$(grep -n -F -m 1 -- "$first" "$LOG" | cut -d: -f1)
    second_line=$(grep -n -F -m 1 -- "$second" "$LOG" | cut -d: -f1)

    if [ -z "$first_line" ] || [ -z "$second_line" ]; then
        echo "  FAIL  order check needs both lines: '$first' / '$second'"
        fail=1
    elif [ "$first_line" -lt "$second_line" ]; then
        echo "  ok    '$first' before '$second'"
    else
        echo "  FAIL  '$first' did not appear before '$second'"
        fail=1
    fi
}

plain_log=$(tr -d '\r' < "$LOG")

ticks=$(printf '%s\n' "$plain_log" \
    | sed -n 's/^Timer ticks *: *\([0-9][0-9]*\).*/\1/p' | tail -n 1)
elapsed=$(printf '%s\n' "$plain_log" \
    | sed -n 's/^Tick check *: *\([0-9][0-9]*\) ticks.*/\1/p' | tail -n 1)
frequency=$(printf '%s\n' "$plain_log" \
    | sed -n 's/^PIT *: channel 0, \([0-9][0-9]*\) Hz.*/\1/p' | tail -n 1)

pmm_free=$(printf '%s\n' "$plain_log" \
    | sed -n 's/^PMM *: *[0-9][0-9]* frames total, \([0-9][0-9]*\) free.*/\1/p' \
    | tail -n 1)
bootinfo=$(printf '%s\n' "$plain_log" \
    | sed -n 's/^Bootinfo *: *\([0-9][0-9]*\) structures.*/\1/p' \
    | tail -n 1)
heap_free=$(printf '%s\n' "$plain_log" \
    | sed -n 's/^Heap test *: .* \([0-9][0-9]*\) bytes free of .*/\1/p' \
    | tail -n 1)
acpi_tables=$(printf '%s\n' "$plain_log" \
    | sed -n 's/^ACPI *: .*, \([0-9][0-9]*\) tables.*/\1/p' \
    | tail -n 1)
acpi_cpus=$(printf '%s\n' "$plain_log" \
    | sed -n 's/^ACPI APIC *: *\([0-9][0-9]*\) CPU(s).*/\1/p' \
    | tail -n 1)
pci_devices=$(printf '%s\n' "$plain_log" \
    | sed -n 's/^PCI *: *\([0-9][0-9]*\) devices.*/\1/p' \
    | tail -n 1)
disk_sectors=$(printf '%s\n' "$plain_log" \
    | sed -n 's/^Disk *: .* \([0-9][0-9]*\) sectors.*/\1/p' \
    | tail -n 1)
page_tables=$(printf '%s\n' "$plain_log" \
    | sed -n 's/^VMM *: 4-level paging, CR3 0x[0-9a-f]* (\([0-9][0-9]*\) tables.*/\1/p' \
    | tail -n 1)

check_minimum "PIT frequency (Hz)" "$frequency" 100
check_minimum "timer ticks at exit" "$ticks" 100
check_minimum "ticks observed by wait" "$elapsed" 100
check_minimum "free frames after VMM setup" "$pmm_free" 1000
check_minimum "page tables allocated" "$page_tables" 4
check_minimum "Limine structures reserved" "$bootinfo" 8
check_minimum "heap bytes free after self-test" "$heap_free" 32768
check_minimum "ACPI tables parsed" "$acpi_tables" 3
check_minimum "ACPI CPUs reported" "$acpi_cpus" 1
check_minimum "PCI devices found" "$pci_devices" 3
check_minimum "SATA disk sectors" "$disk_sectors" 100000

# Sleep must really block for the requested time. At 100 Hz, 40 ms is 4 ticks;
# a no-op sleep would report 0, and a sleep rounded up to a whole slice would
# report 10 or more.
slept=$(printf '%s\n' "$plain_log" \
    | sed -n 's/^Sleeper 0 : woke after \([0-9][0-9]*\) ticks.*/\1/p' \
    | tail -n 1)
check_minimum "ticks slept for a 40 ms request" "$slept" 3
if [ -n "$slept" ] && [ "$slept" -gt 8 ] 2>/dev/null; then
    echo "  FAIL  ticks slept = $slept (expected <= 8: the sleeper waited a full slice)"
    fail=1
fi

# The two spinner threads never call thread_yield(). Thread 1 therefore cannot
# reach its first iteration, and the sleeper cannot be woken, unless IRQ0
# preempts the running thread.
check_order "Thread 1 : iteration 0" "Thread 0 : done"
check_order "Thread 0 : iteration 1" "Thread 1 : done"
check_order "Sleeper 0 : blocked" "Sleeper 0 : woke after"

# Native applications. Each one is a static ELF64 image loaded from /BIN on the
# FAT32 volume through the VFS; no application output is produced by the kernel.
# The order checks tie the kernel's progress lines to the application output, so
# a program that never actually ran cannot satisfy them.
check_order "ELF test    : 32 invalid images rejected" "User mode   : ELF64"
check_order "User mode   : ELF64 loaded from FAT32" "HELLO: hello from a native"
check_order "Process 1   : /BIN/HELLO.ELF" "HELLO: entered at the ELF entry point"
check_order "Process 1   : exited with status 0" "Process 2   : /BIN/ARGVTEST.ELF"
check_order "ARGVTEST: auxv AT_PHNUM = 3" "Process 3   : /BIN/FILETEST.ELF"
check_order "FILETEST: total bytes 27" "Process 4   : /BIN/PROCESS.ELF"
check_order "PROCESS: unknown syscall 999 returned -38" "Process 4   : exited with status 7"
check_order "Process 5   : /BIN/FAULTTEST.ELF" "User fault  : thread \"faulttest\""
check_order "process A private page" "Isolation   : both spinners exited 0"
check_order "Reject      : /BIN/BADSEG.ELF" "Lifecycle   : fork, exec, wait, pipes, sleep, process info and directories from ring 3"
check_order "Lifecycle   : fork, exec, wait, pipes, sleep, process info and directories from ring 3" "FORKTEST: parent sees child pid"
check_order "EXECTEST: exec is transactional, keeps identity, and reports every failure" "WAITTEST: blocking wait collected pid"
check_order "WAITTEST: blocking wait, zombies, ECHILD and multi-child order all correct" "PIPETEST: 2000 bytes through a 1024-byte pipe, blocking both ways"
check_order "PIPETEST: 2000 bytes through a 1024-byte pipe, blocking both ways" "SLEEPTEST: durations, rounding, zero sleep, yield, wake order and input wait correct"
check_order "DIRTEST: enumeration and every error path correct" "Dir check   : 7 root entries"
check_order "Built-ins:" "milestone nine"
check_order "PIPETEST: 2000 bytes through a 1024-byte pipe, blocking both ways" "PIPETEST: descriptor numbers are reused after close"
check_order "Milestone 11: allocator, COW, priorities, sync, FPU and the user memory interface verified" "Shell edge  : quotes, escapes, empty words, pipelines and refusals from ring 3"
check_order "Shell edge  : quotes, escapes, empty words, pipelines and refusals from ring 3" "Shell edge  : 11 commands, 4-stage pipelines and refusals verified, 0 leaked descriptors or pipes"
check_order "shell: /BIN/NOSUCHCOMMAND.ELF: cannot execute (2)" "Lifecycle   : 3 churn rounds"
check_order "Lifecycle   : 3 churn rounds" "User test   : 89 processes created"

# Eight ring 3 page faults are expected: six from the Milestone 9 suite (one
# from FAULTTEST.ELF and five from the copies the leak test faults on purpose)
# plus the two mmaptest children that each try one forbidden store -- one into a
# page mprotect made read-only, one into a page munmap removed. Each must be
# contained to its own process: a kernel that panicked would fail the panic
# check, and a kernel that ignored the fault would never reach the counters.
faults=$(printf '%s\n' "$plain_log" | grep -c -F 'killed by Page fault' || true)
if [ "$faults" -eq 8 ]; then
    echo "  ok    eight ring 3 page faults, each contained to its process"
else
    echo "  FAIL  $faults contained ring 3 page faults (expected 8)"
    fail=1
fi

# Descriptor, dispatch and lifecycle errors must be reported, not swallowed.
# 27 refusals are printed: the Milestone 8 four (closed descriptor read,
# missing-path open, write open on the read-only volume, unknown syscall),
# EBADF/EEXEC/ENOTDIR/ENOEXEC/EINVAL from directory and exec failures, EPIPE
# from a pipe whose reader is gone, the ten malformed pointers, lengths and
# descriptors BADCALL deliberately passes, and the four EPIPE writes PIPETEST's
# dup2 test makes into a pipe whose replaced read end is gone (one per run).
# The count is pinned, so a newly swallowed refusal fails the test.
refusals=$(printf '%s\n' "$plain_log" | grep -c '^Syscall     : ' || true)
if [ "$refusals" -eq 27 ]; then
    echo "  ok    27 refused calls printed their error codes"
else
    echo "  FAIL  $refusals refused calls logged (expected 27)"
    fail=1
fi
for detail in 'refused (-9' 'refused (2, ok)' 'refused (3, ok)' 'refused (4, bad magic)' 'refused (-32)'; do
    if printf '%s\n' "$plain_log" | grep -Fq -- "$detail"; then
        echo "  ok    refusal reported: $detail"
    else
        echo "  FAIL  no refusal with '$detail'"
        fail=1
    fi
done

# Exit statuses are the applications' own. The Milestone 9 suite creates 89
# processes, 6 of which die of their own fault, so 83 reach SYS_EXIT; 55 of
# those use status 0. Milestone 11 adds two self-checking programs (mmaptest and
# fputest) that also exit 0 on success, hence 58. The Milestone 14 shell edge
# cases add seven single-command runs and nine pipeline stages, sixteen of
# which exit 0 (the refused lines exit 2 and are deliberately not counted),
# hence 74. A program whose self-check failed exits 1, which the next check
# catches separately.
clean_exits=$(printf '%s\n' "$plain_log" | grep -c -F 'exited with code 0' || true)
if [ "$clean_exits" -eq 74 ]; then
    echo "  ok    74 processes exited with code 0"
else
    echo "  FAIL  $clean_exits processes exited with code 0 (expected 74)"
    fail=1
fi

if grep -Fq 'exited with code 1 after' "$LOG"; then
    echo "  FAIL  a process exited with code 1 (a self-check inside it failed)"
    fail=1
fi

# The spinners poll SYS_GETTICKS in ring 3 until the counter moves, so a
# non-zero elapsed time means IRQ0 fired while CPL was 3, the CPU switched to
# the thread's kernel stack, the scheduler ran the other process and the
# original one resumed inside ring 3. Ten ticks is one full scheduler slice, so
# reaching it also proves preemption of two ring 3 processes.
for who in spinner-a spinner-b; do
    user_ticks=$(printf '%s\n' "$plain_log" \
        | sed -n "s/^User exit   : thread \"$who\".* after \([0-9][0-9]*\) ticks.*/\1/p" \
        | tail -n 1)
    check_minimum "ticks $who ran in ring 3" "$user_ticks" 10
done

if [ "$fail" -ne 0 ]; then
    echo "FAIL: $MODE boot test (serial log: $LOG)"
    echo "----- last 40 serial lines -----"
    tail -n 40 "$LOG"
    exit 1
fi

echo "PASS: $MODE boot test (serial log: $LOG)"
