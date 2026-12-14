"""Validate the two actual downloads without rebuilding or attaching a disk."""
from hashlib import sha256
import os
from pathlib import Path
import socket
import subprocess
from tempfile import TemporaryDirectory
import time
from zipfile import ZipFile

from PIL import Image

os.chdir(Path(__file__).resolve().parents[1])
downloads = Path("downloads")
out = Path("build/package-test").resolve()
out.mkdir(parents=True, exist_ok=True)


def boot(mode, iso):
    network = mode == "bios"
    log = out / f"{mode}.log"
    log.write_text("")
    with TemporaryDirectory() as tmp:
        sock = tmp + "/monitor"
        env = dict(os.environ, ECHOS_RESOLUTION="1280x800", ECHOS_DISPLAY="none",
                   ECHOS_DISK="none", ECHOS_ISO=str(iso), ECHOS_GPU="",
                   ECHOS_NET="1" if network else "", ECHOS_NIC="e1000-82545em",
                   ECHOS_MEMORY="1024M" if network else "512M",
                   ECHOS_SERIAL=f"file:{log}", ECHOS_MONITOR=f"unix:{sock},server,nowait")
        vm = subprocess.Popen(["scripts/run-qemu.sh", mode], env=env)

        def expect(marker, timeout=12):
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline and vm.poll() is None:
                if marker in log.read_text(errors="replace"):
                    return
                time.sleep(0.1)
            raise RuntimeError(f"Missing {marker!r} in {log}")

        try:
            expect("menubar control centre", 90)
            if network:
                expect("Intel 8086:100f")
                expect("DHCP        : bound")
            else:
                expect("no supported Ethernet device")
            with socket.socket(socket.AF_UNIX) as monitor:
                monitor.connect(sock)

                def keys(*sequence):
                    for key in sequence:
                        monitor.sendall(f"sendkey {key} 50\n".encode())
                        time.sleep(0.55 if key in ("ctrl-spc", "ret", "alt-w", "ctrl-q") else 0.21)

                def shot(name):
                    time.sleep(0.4)
                    path = out / f"{mode}-{name}.ppm"
                    path.unlink(missing_ok=True)
                    monitor.sendall(f"screendump {path}\n".encode())
                    for _ in range(50):
                        time.sleep(0.1)
                        if path.exists() and path.stat().st_size >= 1280 * 800 * 3:
                            with Image.open(path) as image:
                                image.save(path.with_suffix(".png"))
                            return
                    raise RuntimeError(f"Missing screendump {path}")

                keys("ctrl-spc", *"bro", "ret")
                expect("Start page")
                shot("browser")
                if not network:
                    keys("ctrl-l", *"example", "dot", *"com", "ret")
                    expect("lines, Offline")
                    keys("ctrl-l", "slash", *"web", "dot", *"htm", "ret")
                    expect("Local document")
                    shot("guide")
                keys("alt-w")
                expect("'Browser' exited, status 0")
                keys("ctrl-spc", *"ter", "ret")
                expect("Terminal   : window")
                keys(*"net", "ret", *"date", "ret")
                expect("command 'date'")
                shot("terminal")
                keys("alt-w")
                expect("'Terminal' exited, status 0")
                keys("ctrl-spc", *"set", "ret")
                expect("Settings   : window")
                keys("right", "right")
                expect("page 'Network'")
                shot("network")
                keys("alt-w")
                expect("'Settings' exited, status 0")
                keys("ctrl-spc", *"edi", "ret")
                expect("Editor     : window")
                keys("x", "ctrl-s")
                expect("bytes to /HELLO.TXT")
                keys("ctrl-q")
                expect("'Text Editor' exited, status 0")
                assert "PANIC" not in log.read_text(errors="replace")
                print(mode, "networked" if network else "offline", "Live package passed", flush=True)
        finally:
            vm.terminate()
            vm.wait(timeout=10)


def main():
    subprocess.run(["sha256sum", "-c", "SHA256SUMS"], cwd=downloads, check=True)
    iso = downloads / "echOS-Live.iso"
    with TemporaryDirectory() as tmp, ZipFile(downloads / "echOS-VMware.zip") as archive:
        vmx = archive.read("echOS.vmx")
        assert vmx == Path("packaging/echOS.vmx").read_bytes()
        assert b'ethernet0.virtualDev = "e1000"' in vmx
        assert b'ethernet0.connectionType = "nat"' in vmx
        disc = Path(archive.extract("echOS-Web.iso", tmp))
        data = disc.read_bytes()
        assert data == iso.read_bytes()
        assert archive.read("echOS-Web.iso.sha256").decode().split()[0] == sha256(data).hexdigest()
        assert b"web.test\0" not in data
        boot("bios", disc)
        boot("uefi", iso)


if __name__ == "__main__":
    main()
