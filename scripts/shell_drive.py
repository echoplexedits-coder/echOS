#!/usr/bin/env python3
"""EchOS — drive the interactive shell through the QEMU monitor.

Usage:

    python3 scripts/shell_drive.py SOCKET LOG < scenario

The scenario is ordinary Python executed with these names in scope:

    send(text)                 type text; a trailing newline submits the line
    ctrl(key)                  send one control chord, e.g. ctrl("c")
    run_test(command, tag)     run a test program and require its summary line
                               to say failures=0
    command(text, marker)      type a line and require `marker` to appear
    expect(marker)             require `marker` to appear now
    no_marker(marker)          require `marker` never appears
    require(condition, why)    record a failure when a Python condition is false
    failures                   the list of failures (the exit status is 1 if
                               anything is in it)

Every marker has to come from the guest: the driver only reads the serial log.
Keystrokes are echoed by the terminal, so a check that must not be satisfied by
the echo uses `after(before, ...)` bookkeeping via expect(..., new=True).
"""
import socket
import sys
import time

socket_path, log_path = sys.argv[1], sys.argv[2]

KEY_NAMES = {
    "\n": "ret",
    " ": "spc",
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
    ">": "shift-dot",
    "\\": "backslash",
    "&": "shift-7",
    "%": "shift-5",
    "!": "shift-1",
    "*": "shift-8",
    "(": "shift-9",
    ")": "shift-0",
    "#": "shift-3",
    "+": "shift-equal",
    "[": "bracket_left",
    "]": "bracket_right",
}

failures = []
connection = None


def connect():
    global connection
    deadline = time.time() + 10
    while time.time() < deadline:
        try:
            sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            sock.connect(socket_path)
            connection = sock
            return
        except OSError:
            time.sleep(0.2)
    sys.exit("could not connect to the QEMU monitor")


def _key_name(character):
    if character.isdigit():
        return character
    if character.isalpha():
        lower = character.lower()
        return lower if character == lower else "shift-" + lower
    return KEY_NAMES.get(character)


def send(text, settle=0.25):
    for character in text:
        name = _key_name(character)
        if name is None:
            sys.exit("no QEMU key name for %r" % character)
        connection.sendall(("sendkey %s\n" % name).encode())
        time.sleep(0.035)
    time.sleep(settle)


def ctrl(key, settle=0.3):
    connection.sendall(("sendkey ctrl-%s\n" % key).encode())
    time.sleep(settle)


def log_text():
    try:
        with open(log_path, "rb") as handle:
            return handle.read().decode("utf-8", "replace")
    except FileNotFoundError:
        return ""


def occurrences(marker):
    return log_text().count(marker)


def wait_for(marker, timeout=25.0, after=None):
    deadline = time.time() + timeout
    while time.time() < deadline:
        text = log_text()
        if after is None:
            if marker in text:
                return True
        elif text.count(marker) > after:
            return True
        time.sleep(0.15)
    return False


def require(condition, why):
    if condition:
        print("  ok    %s" % why)
    else:
        print("  FAIL  %s" % why)
        failures.append(why)


def command(text, marker, description=None, timeout=25.0):
    """Type a line and require `marker` to appear at least once more."""
    description = description or text
    before = occurrences(marker)
    send(text + "\n")
    require(wait_for(marker, timeout, after=before), description)


def expect(marker, description=None, timeout=25.0):
    description = description or marker
    require(wait_for(marker, timeout), description)


def run_test(program, tag, timeout=120.0):
    """Run a test program and require its own summary to report no failures."""
    send(program + "\n")
    if not wait_for("TEST-END %s " % tag, timeout):
        require(False, "%s produced a summary line" % program)
        return
    summary = None
    for line in log_text().splitlines():
        if line.startswith("TEST-END %s " % tag):
            summary = line
    require(summary is not None and summary.rstrip().endswith("failures=0"),
            "%s passed (%s)" % (program, summary.strip() if summary else "?"))


connect()
exec(compile(sys.stdin.read(), "<scenario>", "exec"), globals())

if failures:
    print("%d job-control check(s) failed" % len(failures))
    sys.exit(1)
print("all shell-driven checks passed")
