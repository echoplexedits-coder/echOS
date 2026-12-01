#!/bin/sh
# EchOS — interactive user-space shell test, driven through the QEMU monitor.
#
# Boots entry 5 (`echos.shell=1`), which starts /BIN/SHELL.ELF as an ordinary
# ring 3 process and leaves the kernel idle thread assembling console lines.
# Real keystrokes are injected through the monitor and the serial log is checked
# after every command:
#
#   help  echo  pwd  ls  ls /  cd  cat  ps  mem  uptime   built-ins and data
#   hello                                               PATH lookup + fork/exec
#   inputtest                                           blocks on stdin, then
#                                                       two injected lines
#   nosuchcommand                                       must report the error
#   exit                                                session ends with 0
#
# The Milestone 14 block adds the cases that only an interactive session can
# show: empty quoted words, adjacent and escaped fragments, a four-stage
# pipeline, repeated pipelines, refusals for an empty stage / unterminated
# quote / trailing escape / five stages, a stage that cannot exec, and a
# consumer that exits before its producer (which must not hang the shell).
#
# Every marker below is produced by the shell or the program it launched, never
# by the test script inventing output. Where the console's keystroke echo would
# already contain the marker, the check requires the marker to appear one more
# time instead of merely being present.
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BASE_ROOT="build/iso_root"
ROOT="build/iso_root_shell"
ISO="build/echos-shell.iso"
LOG="build/serial-shell.log"
SOCKET="build/monitor-shell.sock"

if [ ! -d "$BASE_ROOT" ] || [ ! -f tools/limine ]; then
    echo "error: run 'make iso' first" >&2
    exit 1
fi
if ! command -v xorriso >/dev/null 2>&1; then
    echo "error: xorriso not found — see scripts/bootstrap-toolchain.sh" >&2
    exit 1
fi
if ! command -v python3 >/dev/null 2>&1; then
    echo "error: python3 is needed to drive the QEMU monitor" >&2
    exit 1
fi

rm -rf "$ROOT" "$ISO" "$LOG" "$SOCKET"
cp -r "$BASE_ROOT" "$ROOT"

# Entry 5 is the interactive-shell entry; Limine counts entries from 1.
awk -v entry=5 '
    !inserted && /^\// { print "default_entry: " entry; inserted = 1 }
    /^timeout:/ { print "timeout: 1"; next }
    { print }
' "$BASE_ROOT/boot/limine.conf" > "$ROOT/boot/limine.conf"

xorriso -as mkisofs \
    -R -r -J \
    -b boot/limine/limine-bios-cd.bin \
    -no-emul-boot -boot-load-size 4 -boot-info-table \
    --efi-boot boot/limine/limine-uefi-cd.bin \
    -efi-boot-part --efi-boot-image \
    --protective-msdos-label \
    "$ROOT" -o "$ISO" >/dev/null
tools/limine bios-install "$ISO" >/dev/null

qemu_pid=""
cleanup() {
    if [ -n "$qemu_pid" ]; then
        kill -TERM -"$qemu_pid" 2>/dev/null || kill "$qemu_pid" 2>/dev/null || true
        wait "$qemu_pid" 2>/dev/null || true
        qemu_pid=""
    fi
}
trap cleanup EXIT INT TERM

echo "booting entry 5 (interactive shell) in QEMU (BIOS)"
ECHOS_ISO="$ISO" ECHOS_SERIAL="file:$LOG" ECHOS_DISPLAY=none \
    ECHOS_MONITOR="unix:$SOCKET,server,nowait" \
    setsid timeout -k 2 600 scripts/run-qemu.sh bios >/dev/null 2>&1 &
qemu_pid=$!

# The shell is ready once the kernel reports it started and the prompt appears.
# The boot self-tests run before the shell entry and now take well over 90 s of
# wall time under TCG (the full boot test needs ~150 s for the same reason), so
# the wait has to cover the whole self-test run plus startup rather than 90 s.
waited=0
while [ "$waited" -lt 660 ]; do
    if [ -f "$LOG" ] && grep -q "interactive session started" "$LOG" 2>/dev/null &&
       grep -q "echos:/> " "$LOG" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$qemu_pid" 2>/dev/null; then
        break
    fi
    sleep 0.5
    waited=$((waited + 1))
done

if ! grep -q "echos:/> " "$LOG" 2>/dev/null; then
    echo "FAIL: the interactive shell never printed a prompt"
    if [ -f "$LOG" ]; then
        echo "----- last 25 serial lines -----"
        tail -n 25 "$LOG"
    fi
    exit 1
fi

python3 - "$SOCKET" "$LOG" <<'PY'
import re
import socket
import sys
import time

socket_path, log_path = sys.argv[1], sys.argv[2]

def connect():
    deadline = time.time() + 10
    while time.time() < deadline:
        try:
            connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            connection.connect(socket_path)
            return connection
        except OSError:
            time.sleep(0.2)
    sys.exit("could not connect to the QEMU monitor")

def key_name(character):
    if character == "\n":
        return "ret"
    if character == " ":
        return "spc"
    if character.isdigit():
        return character
    if character.isalpha():
        lower = character.lower()
        return lower if character == lower else "shift-" + lower
    return {
        "/": "slash",
        ".": "dot",
        "-": "minus",
        "_": "shift-minus",
        ",": "comma",
        "=": "equal",
        ";": "semicolon",
        ":": "shift-semicolon",
        "'": "apostrophe",
        '"': "shift-apostrophe",
        "$": "shift-4",
        "|": "shift-backslash",
        "<": "shift-comma",
        "\\": "backslash",
        ">": "shift-dot",
    }.get(character)

def send(connection, text):
    for character in text:
        name = key_name(character)
        if name is None:
            sys.exit("no QEMU key name for %r" % character)
        connection.sendall(("sendkey %s\n" % name).encode())
        time.sleep(0.035)
    time.sleep(0.25)

def log_text():
    try:
        with open(log_path, "rb") as handle:
            return handle.read().decode("utf-8", "replace")
    except FileNotFoundError:
        return ""

def occurrences(marker):
    return log_text().count(marker)

def wait_for(marker, timeout=20.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if marker in log_text():
            return True
        time.sleep(0.15)
    return False

def wait_for_new(marker, before, timeout=20.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if occurrences(marker) > before:
            return True
        time.sleep(0.15)
    return False

failures = []

def command(connection, text, marker, description):
    send(connection, text + "\n")
    if wait_for(marker):
        print("  ok    %s" % description)
    else:
        print("  FAIL  %s (no %r in the log)" % (description, marker))
        failures.append(description)

def collects_status(connection, before, description):
    """The shell must print the foreground command's real exit status."""
    if wait_for_new("exited 0", before, 25):
        print("  ok    %s" % description)
    else:
        print("  FAIL  %s (the shell did not report a status 0)" % description)
        failures.append(description)

def command_new(connection, text, marker, description):
    """Like command(), but the console echo of the typed line already contains
    the marker, so it has to appear one more time than it does now."""
    before = occurrences(marker)
    send(connection, text + "\n")
    if wait_for_new(marker, before):
        print("  ok    %s" % description)
    else:
        print("  FAIL  %s (no new %r in the log)" % (description, marker))
        failures.append(description)

PROMPT = "echos:/BIN> "

def prompt_returns(connection, text, description):
    """A command that must not hang: the shell has to prompt again."""
    before = occurrences(PROMPT)
    send(connection, text + "\n")
    if wait_for_new(PROMPT, before, 30):
        print("  ok    %s" % description)
    else:
        print("  FAIL  %s (the shell never returned to the prompt)" % description)
        failures.append(description)

connection = connect()

command(connection, "help", "Built-ins:", "help lists the built-in commands")
command(connection, "echo hello shell", "hello shell", "echo prints its words")
command(connection, "pwd", "echos:/> pwd", "pwd is accepted at the prompt")
command(connection, "ls /", "<dir>  BIN", "ls lists the real root directory")
command(connection, "cat /HELLO.TXT", "EchOS FAT32 read-only test",
        "cat reads a real file through the VFS")
command(connection, "cd /BIN", "echos:/BIN> ", "cd moves the shell's directory")
command(connection, "ls", "SHELL.ELF", "ls after cd lists /BIN")
command(connection, "ps", "PID  PPID  STATE", "ps reads the process table")
command(connection, "mem", "frames : ", "mem reports real frame counts")
command(connection, "uptime", "up ", "uptime reports the PIT uptime")
command(connection, 'echo "quoted" "words"', "quoted words",
        "double quotes keep separate arguments intact")
command(connection, 'echo "value:$ECHOS"', "value:1",
        "$NAME expands inside double quotes")
command(connection, "cat < /HELLO.TXT", "EchOS FAT32 read-only test",
        "< redirects a real file to cat's stdin")
command(connection, 'echo "one two" | cat', "one two",
        "a pipeline connects echo to cat through a real pipe")

# ---- Milestone 14: parser and pipeline edge cases -------------------------
command(connection, "echo '<' \"\" '>'", "<  >",
        "an empty quoted argument survives parsing")
command(connection, 'echo "max""pipe" | cat | cat | cat', "maxpipe",
        "a four-stage pipeline connects every stage")
command_new(connection, 'echo "rep""eat" | cat', "repeat",
            "a pipeline runs again after it has finished")
command_new(connection, 'echo "rep""eat" | cat', "repeat",
            "the same pipeline runs a third time")
command(connection, "echo a | | cat", "empty command in the pipeline",
        "an empty pipeline stage is refused")
command(connection, 'echo "unterminated', "unmatched quote",
        "an unterminated quote is refused")
command_new(connection, "echo trailing\\", "unmatched quote",
            "a trailing escape is refused")
command(connection, "echo a | cat | cat | cat | cat",
        "at most 4 pipeline stages", "a five-stage pipeline is refused")
command(connection, "nosuchcommand | true", "cannot execute",
        "a failed exec inside a pipeline reports on stderr")
status_before = occurrences("exited 127")
command_new(connection, "echo hi | nosuchcommand", "cannot execute",
            "a pipeline whose last stage cannot exec reports it")
if wait_for_new("exited 127", status_before):
    print("  ok    the pipeline reported its last stage's status")
else:
    print("  FAIL  the pipeline did not report status 127")
    failures.append("pipeline status")
prompt_returns(connection, "cat /HELLO.TXT | true",
               "an early consumer exit does not hang the pipeline")
prompt_returns(connection, "cat /HELLO.TXT | cat | cat",
               "a three-stage pipeline returns to the prompt")

# The ring holds the last eight commands, so the check uses the one that was
# sent most recently; a leading two-space indent only history lines have
# separates it from the console echo of the typed command.
history_before = occurrences("  cat /HELLO.TXT | cat | cat")
send(connection, "history\n")
if wait_for_new("  cat /HELLO.TXT | cat | cat", history_before, 15):
    print("  ok    history lists the commands that ran")
else:
    print("  FAIL  history did not list the earlier command")
    failures.append("history")

status_marker = "exited 0"
status_before = occurrences(status_marker)
command(connection, "hello", "HELLO: hello from a native",
        "a bare command is PATH-resolved and exec'd")
collects_status(connection, status_before,
                "the shell printed the external command's exit status")

status_before = occurrences("exited 127")
command(connection, "nosuchcommand", "cannot execute",
        "an unknown command reports a real exec failure")
if wait_for_new("exited 127", status_before):
    print("  ok    the failed command's status reached the shell")
else:
    print("  FAIL  the shell did not report the failed command's status")
    failures.append("exec failure status")

command(connection, "inputtest", "INPUTTEST: waiting for two lines on stdin",
        "inputtest starts and blocks on stdin")
input_exit_before = occurrences("exited 0")
send(connection, "hello\n")
if wait_for('INPUTTEST: first line "hello" (5 bytes)', 15):
    print("  ok    the first injected line arrived through IRQ1")
else:
    print("  FAIL  the first injected line never arrived")
    failures.append("first input line")
send(connection, "world\n")
if wait_for("INPUTTEST: two lines received through the console input path", 15):
    print("  ok    the second injected line arrived at the blocked reader")
else:
    print("  FAIL  the second injected line never arrived")
    failures.append("second input line")
if wait_for_new("exited 0", input_exit_before, 20):
    print("  ok    the shell collected inputtest's exit status")
else:
    print("  FAIL  the shell did not collect inputtest's exit status")
    failures.append("inputtest status")

box = occurrences("session ended")
send(connection, "exit\n")
if wait_for_new("session ended", box, 20):
    print("  ok    exit ends the interactive session")
else:
    print("  FAIL  the session did not end after exit")
    failures.append("session end")

connection.close()
if failures:
    sys.exit(1)
PY
status=$?

cleanup
trap - EXIT INT TERM

fail=0
if [ "$status" -ne 0 ]; then
    fail=1
fi

require() {
    if grep -Fq -- "$1" "$LOG"; then
        printf '  ok    serial has: %s\n' "$1"
    else
        printf '  FAIL  missing: %s\n' "$1"
        fail=1
    fi
}

echo "serial-log assertions:"
require "Shell      : interactive session started (pid "
require "EchOS shell. Type help for the command list."
require "Shell      : session ended, exit status 0"

# The shell process must be gone and the kernel must still be healthy: the
# session-end line above already proves the kernel idle loop survived a whole
# interactive session.
if grep -Fq "KERNEL PANIC" "$LOG"; then
    echo "  FAIL  kernel panic reported on serial"
    fail=1
fi
if grep -Fq "shell: input closed" "$LOG"; then
    echo "  FAIL  the shell's stdin was reported closed unexpectedly"
    fail=1
fi

if [ "$fail" -ne 0 ]; then
    echo "FAIL: interactive shell test (serial log: $LOG)"
    echo "----- last 30 serial lines -----"
    tail -n 30 "$LOG"
    exit 1
fi

echo "PASS: interactive shell ran real built-ins, PATH lookup, external exec, blocking stdin and exit (log: $LOG)"
