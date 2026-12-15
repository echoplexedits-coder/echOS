#!/usr/bin/env python3
"""Boot the private runtime tests, then drive the real Aurora Terminal."""
import os
from pathlib import Path
import re
import socket
import subprocess
import tempfile
import time

out = Path("build/firefox-run")
version = re.compile(r"Mozilla Firefox [0-9]+(?:\.[0-9]+)+(?:esr)?")


def boot(mode, desktop=False, window=False):
    log = out / ("window.log" if window else "terminal.log" if desktop else mode + ".log")
    log.write_text("")
    image = out / ("echOS-Live.iso" if desktop else "runtime-test.iso")
    with tempfile.TemporaryDirectory() as tmp:
        sock = tmp + "/qemu"
        env = dict(os.environ, ECHOS_DISPLAY="none", ECHOS_DISK="none",
                   ECHOS_MEMORY="1536M", ECHOS_ISO=str(image), ECHOS_NET="",
                   ECHOS_SERIAL=f"file:{log}", ECHOS_MONITOR=f"unix:{sock},server,nowait")
        vm = subprocess.Popen(["scripts/run-qemu.sh", mode], env=env)

        def until(marker):
            deadline = time.monotonic() + 150
            while time.monotonic() < deadline:
                text = log.read_text(errors="replace")
                if vm.poll() is not None or re.search(r"PANIC|User fault|EXCEPTION", text):
                    break
                if window and "no DISPLAY environment variable specified" in text:
                    raise RuntimeError(f"Firefox requires a display server. See {log}")
                if marker in text:
                    return text
                time.sleep(0.2)
            raise RuntimeError(f"{log} did not reach {marker!r}\n{text[-1300:]}")

        try:
            if not desktop:
                text = until("GNU tests finished")
                for label in ("glibc", "ld-trace", "firefox"):
                    if f"GNU test {label} status=0\n" not in text:
                        raise RuntimeError(text[-1300:])
                for marker in ("Mozilla SQLite 3.", "glibc mapping, TLS and pthread join passed",
                               "packet boundaries and sender credentials passed", "pipe round trip passed", "libstdc++.so.6 => /LIB/",
                               "libm.so.6 => /LIB/", "libgcc_s.so.1 => /LIB/",
                               "libc.so.6 => /LIB/"):
                    if marker not in text:
                        raise RuntimeError(f"Missing {marker} in {log}")
            else:
                until("menubar control centre")
                with socket.socket(socket.AF_UNIX) as monitor:
                    monitor.connect(sock)

                    def keys(*seq):
                        for key in seq:
                            monitor.sendall(f"sendkey {key} 40\n".encode())
                            time.sleep(0.5 if key in ("ctrl-spc", "ret") else 0.2)

                    keys("ctrl-spc", *"ter", "ret")
                    until("built-in VFS interpreter")
                    if window:
                        keys(*"firefox", "spc", "minus", "minus", *"window", "ret")
                        until("command 'firefox --window'")
                        until("'Firefox' from pid")
                        return
                    keys(*"firefox", "spc", "minus", "minus", *"version", "ret")
                    text = until("Terminal   : Firefox version check passed")
                    time.sleep(0.6)
                    shot = out / "terminal.ppm"
                    shot.unlink(missing_ok=True)
                    monitor.sendall(f"screendump {shot}\n".encode())
                    time.sleep(1)
                    # Run a second application after Firefox tears down.
                    keys(*"linux", "ret")
                    until("Linux PIE passed")
            match = version.search(text)
            if not match:
                raise RuntimeError(f"No Firefox version in {log}")
            print(f"PASS {log}  {match.group()}", flush=True)
        finally:
            vm.terminate()
            vm.wait(timeout=15)


if __name__ == "__main__":
    boot("bios")
    boot("uefi")
    boot("bios", desktop=True)
