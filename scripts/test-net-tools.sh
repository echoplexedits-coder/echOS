#!/bin/sh
# EchOS — the network tools, exercised from the interactive shell.
#
# Boots entry 5 (the ring 3 shell) with a real VirtIO-net device, a host-side
# echo service and a monitor socket, then types real commands and checks the
# console output:
#
#   ip                    live address, mask, gateway, DNS, MAC
#   ip route              the default route the stack would use
#   netstat               the kernel's own packet counters
#   ping 10.0.2.2 3       real ICMP echo requests through the device
#   nslookup example.com  a DNS query over UDP to the DHCP server
#   udptest               a UDP request/response with the host service
#
# The target address is the QEMU user-networking gateway the DHCP lease named;
# it is this script's choice of destination, never something the kernel is told
# to assume.
#
# Environment:
#   ECHOS_SHELL_TIMEOUT  seconds to wait for the shell prompt (default 280)
set -eu

cd "$(dirname "$0")/.."
. scripts/toolenv.sh

BASE_ROOT="build/iso_root"
ROOT="build/iso_root_nettools"
ISO="build/echos-nettools.iso"
LOG="build/serial-nettools.log"
SOCKET="build/monitor-nettools.sock"
SERVERS_LOG="build/nettools-servers.log"
WAIT="${ECHOS_SHELL_TIMEOUT:-280}"

if [ ! -d "$BASE_ROOT" ] || [ ! -f tools/limine ]; then
    echo "error: run 'make iso' first" >&2
    exit 1
fi

scripts/mk-testdisk.sh >/dev/null

rm -rf "$ROOT" "$ISO" "$LOG" "$SOCKET"
cp -r "$BASE_ROOT" "$ROOT"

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

python3 scripts/net-echo-servers.py 2>"$SERVERS_LOG" &
SERVERS_PID=$!

qemu_pid=""
cleanup() {
    kill "$SERVERS_PID" 2>/dev/null || true
    if [ -n "$qemu_pid" ]; then
        kill -TERM -"$qemu_pid" 2>/dev/null || kill "$qemu_pid" 2>/dev/null || true
        wait "$qemu_pid" 2>/dev/null || true
        qemu_pid=""
    fi
}
trap cleanup EXIT INT TERM

echo "booting entry 5 (interactive shell) with virtio-net"
ECHOS_ISO="$ISO" ECHOS_SERIAL="file:$LOG" ECHOS_DISPLAY=none ECHOS_NET=1 \
    ECHOS_MONITOR="unix:$SOCKET,server,nowait" \
    setsid timeout -k 2 "$WAIT" scripts/run-qemu.sh bios >/dev/null 2>&1 &
qemu_pid=$!

waited=0
while [ "$waited" -lt "$WAIT" ]; do
    if [ -f "$LOG" ] && grep -q "echos:/> " "$LOG" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$qemu_pid" 2>/dev/null; then
        break
    fi
    sleep 1
    waited=$((waited + 1))
done

if ! grep -q "echos:/> " "$LOG" 2>/dev/null; then
    echo "FAIL: the interactive shell never printed a prompt"
    tail -n 20 "$LOG" 2>/dev/null || true
    exit 1
fi

python3 - "$SOCKET" "$LOG" <<'PY'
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


KEYS = {
    "\n": "ret", " ": "spc", "/": "slash", ".": "dot", "-": "minus",
    "_": "shift-minus", ":": "shift-semicolon",
}
for digit in "0123456789":
    KEYS[digit] = digit
for letter in "abcdefghijklmnopqrstuvwxyz":
    KEYS[letter] = letter
    KEYS[letter.upper()] = "shift-" + letter


def send(connection, text):
    for character in text:
        name = KEYS.get(character)
        if name is None:
            sys.exit("no QEMU key name for %r" % character)
        # A short hold time keeps each key's release from overlapping the
        # next one; the default 100 ms made Return unreliable.
        connection.sendall(("sendkey %s 25\n" % name).encode())
        time.sleep(0.05)
    # Return is sent on its own, with a pause before and after, so the
    # terminal sees a complete line instead of it running into the next key.
    time.sleep(0.25)
    connection.sendall(b"sendkey ret 60\n")
    time.sleep(0.4)


def log_text():
    try:
        with open(log_path, "rb") as handle:
            return handle.read().decode("utf-8", "replace")
    except FileNotFoundError:
        return ""


def wait_for(marker, timeout=25.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if marker in log_text():
            return True
        time.sleep(0.15)
    return False


failures = []


def command(connection, text, marker, description):
    send(connection, text)
    if wait_for(marker):
        print("  ok    %s" % description)
    else:
        print("  FAIL  %s (no %r)" % (description, marker))
        failures.append(description)


monitor = connect()
command(monitor, "ip", "eth0: inet ",
        "ip prints the address DHCP acquired")
command(monitor, "ip", "gateway ",
        "ip prints the gateway from the lease")
command(monitor, "ip route", "default via ",
        "ip route prints the stack's default route")
command(monitor, "netstat", "rx packets",
        "netstat prints the stack's own counters")
command(monitor, "ping 10.0.2.2 3", "rtt min/avg/max",
        "ping measured real round-trip times")
command(monitor, "ping 10.0.2.2 3", "0 lost",
        "every ICMP echo request was answered")
command(monitor, "nslookup example.com", "has address ",
        "nslookup resolved a name over UDP")
command(monitor, "udptest", "bytes echoed on port",
        "udptest exchanged a datagram with the host")
command(monitor, "netstat", "checksum errs : 0",
        "the stack rejected no malformed frame")

# A name that cannot resolve must be reported as a failure, not invented.
send(monitor, "nslookup no-such-host.invalid\n")
if wait_for("did not resolve", 20.0):
    print("  ok    nslookup reported a name that does not resolve")
else:
    print("  FAIL  nslookup did not report the failure")
    failures.append("nslookup negative")

monitor.close()

if failures:
    print("FAIL: network tools (%d problem(s))" % len(failures))
    exit(1)
print("PASS: network tools (serial log: %s)" % log_path)
PY
