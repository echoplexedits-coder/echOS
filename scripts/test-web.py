#!/usr/bin/env python3
"""Boot isolated echOS Live images against a loopback-only TLS fixture."""
import http.server
import io
import os
from pathlib import Path
import re
import socket
import ssl
import subprocess
import tempfile
import threading
import time

from PIL import Image

os.chdir(Path(__file__).resolve().parents[1])
out = Path("build/web-test").resolve()
out.mkdir(parents=True, exist_ok=True)
requests = []
release = threading.Event()
page = b"""<h1 style="font-size:36px;color:#104680;background-color:#e6efff;padding:8px">Aurora Web</h1>
<p>Verified TLS and anti-aliased text.</p>
<img src="../sample.png" alt="PNG"><img src="./assets/../../sample.jpg" alt="JPEG">
<ul><li>First item</li><li>Second item</li></ul>
<a href="/next">Follow this link</a>""" + b"<p>More text</p>" * 20 + b"<!--" + b"x" * 48000 + b"-->"


class Site(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        requests.append(self.path)
        data = page
        if self.path in ("/", "/docs/moved"):
            self.send_response(301 if self.path == "/" else 302)
            self.send_header("Location", "/docs/moved" if self.path == "/" else "./final")
            data = b""
        else:
            self.send_response(200)
            if self.path == "/slow":
                release.wait(10)
            if self.path == "/again":
                self.send_header("Transfer-Encoding", "chunked")
                self.end_headers()
                self.wfile.write(b"5\r\nHello\r\n6\r\n again\r\n0\r\n\r\n")
                return
            if self.path.startswith("/sample."):
                png = self.path.endswith(".png")
                image = Image.new("RGB", (144, 44), "#20b580" if png else "#fb8531")
                buf = io.BytesIO()
                image.save(buf, "PNG" if png else "JPEG", quality=95)
                data = buf.getvalue()
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def until(test, timeout=15):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if test():
            return
        time.sleep(0.1)
    raise RuntimeError(f"Timed out waiting for {test.__code__.co_firstlineno}, see {out}")


def boot(mode):
    requests.clear()
    release.clear()
    log = out / (mode + ".log")
    log.write_text("")
    def text():
        return log.read_text(errors="replace")
    with tempfile.TemporaryDirectory() as tmp:
        sock = tmp + "/qemu"
        nic = "virtio-net-pci" if mode == "bios" else "e1000-82545em"
        env = dict(os.environ, ECHOS_RESOLUTION="1280x800", ECHOS_NET="1", ECHOS_NIC=nic, ECHOS_GPU="1" if mode=="bios" else "", ECHOS_DISPLAY="none", ECHOS_DISK="none",
                   ECHOS_ISO=str(out/"echOS-Live.iso"), ECHOS_SERIAL=f"file:{log}",
                   ECHOS_MONITOR=f"unix:{sock},server,nowait")
        vm = subprocess.Popen(["scripts/run-qemu.sh", mode], env=env)
        try:
            until(lambda: "menubar control centre" in text(), 70)
            assert ("VirtIO-net: legacy device" if mode == "bios" else "Intel 8086:100f") in text()
            assert "DHCP        : bound" in text()
            with socket.socket(socket.AF_UNIX) as monitor:
                monitor.connect(sock)
                def keys(*seq):
                    for key in seq:
                        monitor.sendall(f"sendkey {key} 40\n".encode())
                        time.sleep(0.45 if key in ("ctrl-spc", "ret") else 0.16)
                def shot(name):
                    path = out / f"{mode}-{name}.ppm"
                    path.unlink(missing_ok=True)
                    time.sleep(0.3)
                    monitor.sendall(f"screendump {path}\n".encode())
                    until(lambda: path.exists() and path.stat().st_size > 100000)
                    time.sleep(0.2)
                    return Image.open(path).convert("RGB")
                keys("ctrl-spc", "b", "r", "o", "ret")
                until(lambda: "Start page" in text())
                shot("home").save(out / f"{mode}-home.png")
                # At the fixed test resolution the cursor starts over Browser guide.
                monitor.sendall(b"mouse_button 1\n")
                time.sleep(0.16)
                monitor.sendall(b"mouse_button 0\n")
                until(lambda: "Local document" in text())
                shot("guide").save(out / f"{mode}-guide.png")
                assert not requests
                # Exercise in-place address editing before the GET.
                keys("ctrl-l", *"web", "dot", *"tet", "left", "s", "ret")
                until(lambda: text().count("inline image 144x44 decoded") == 2)
                assert requests == ["/", "/docs/moved", "/docs/final", "/sample.png", "/sample.jpg"], requests
                assert "TLS 1.2 verified" in text()
                x, y = map(int, re.search(r"window \d+ at \((\d+),(\d+)\) 840x544", text()).groups())
                frame = shot("page").crop((x, y, x+840, y+544))
                frame.save(out / f"{mode}.png")
                colors = frame.getcolors(100000)
                assert sum(n for n,c in colors if c == (32,181,128)) > 5600
                assert sum(n for n,c in colors if all(abs(a-b)<5 for a,b in zip(c,(251,133,49)))) > 5600
                title = frame.crop((42, 83, 320, 145))
                assert len(title.getcolors(100000)) > 32, "no antialiasing"
                assert sum(n for n,c in title.getcolors(100000) if c == (230,239,255)) > 5000
                keys("ctrl-f", *"verified")
                found = shot("find").crop((x, y+60, x+840, y+510))
                assert sum(n for n,c in found.getcolors(100000) if c == (255,219,116)) > 200, "missing find highlight"
                keys("esc", "pgdn")
                assert shot("scroll").crop((x,y+60,x+840,y+510)).tobytes() != frame.crop((0,60,840,510)).tobytes()
                keys("ctrl-l", *"wrong", "dot", *"test", "ret")
                until(lambda: "Page unavailable" in text())
                assert len(requests) == 5, "wrong hostname reached HTTP"
                keys("ctrl-l", *"web", "dot", *"test", "slash", *"slow", "ret")
                until(lambda: "/slow" in requests)
                before = shot("busy").crop((x+274,y+12,x+760,y+48))
                keys("ctrl-l", "z")
                after = shot("typing").crop((x+274,y+12,x+760,y+48))
                assert before.tobytes() != after.tobytes(), "toolbar stalled during GET"
                keys("esc", "esc", "alt-home")
                until(lambda: "Start page, 3 recent pages" in text())
                release.set()
                # A new worker must be able to reclaim the single TCP endpoint.
                keys("ctrl-l", *"web", "dot", *"test", "slash", *"again", "ret")
                until(lambda: text().count("TLS 1.2 verified") == 2)
                assert requests[-1] == "/again"
                keys("alt-w")
                until(lambda: "'Browser' exited, status 0" in text())
                assert "PANIC" not in text() and "GPU selftest:" in text()
                if mode == "bios":
                    for stage in ("present", "reset", "recreate"):
                        assert f"GPU selftest: {stage} OK" in text()
                else:
                    assert "no GPU, software fallback active" in text()
                print(mode, nic, "offline guide, TLS, redirects, rejection, PNG/JPEG, fonts, find, scroll, edit, cancel and chunked reload passed")
        finally:
            release.set()
            vm.terminate()
            vm.wait(timeout=10)


def main():
    with tempfile.TemporaryDirectory() as tmp:
        def openssl(*args):
            subprocess.run(["openssl", *args], cwd=tmp, check=True, stderr=subprocess.DEVNULL)
        openssl("req","-x509","-newkey","rsa:2048","-nodes","-keyout","ca.key","-out",
                "ca.pem","-days","2","-subj","/CN=echOS test only")
        openssl("req","-new","-newkey","rsa:2048","-nodes","-keyout","server.key",
                "-out","server.csr","-subj","/CN=web.test")
        Path(tmp,"ext").write_text("subjectAltName=DNS:web.test\n")
        openssl("x509","-req","-in","server.csr","-CA","ca.pem","-CAkey","ca.key",
                "-CAcreateserial","-days","1","-extfile","ext","-out","server.pem")
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(tmp+"/server.pem", tmp+"/server.key")
        with http.server.ThreadingHTTPServer(("127.0.0.1",443), Site) as server:
            server.socket = ctx.wrap_socket(server.socket, server_side=True)
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                env = dict(os.environ, ECHOS_WEB_TEST_CA=tmp+"/ca.pem")
                subprocess.run(["scripts/mk-testdisk.sh","web-test"], env=env, check=True)
                subprocess.run(["scripts/mkiso.sh","web-test"], check=True)
                for mode in ("bios", "uefi"):
                    boot(mode)
            finally:
                server.shutdown()


if __name__ == "__main__":
    main()
