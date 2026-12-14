#!/usr/bin/env python3
"""Install trusted local Debian amd64 runtime files into a private test disk."""
from pathlib import Path
import os
import re
import subprocess
import sys

out = Path("build/firefox-run")
image = out / "live.img"
firefox = Path(sys.argv[1]).resolve(strict=True)
system = Path(os.environ.get("ECHOS_GNU_LIB", "/lib/x86_64-linux-gnu"))
loader = system / "ld-linux-x86-64.so.2"
manifest = firefox.parent / "dependentlibs.list"
files = {"/BIN/FIREFOX.GNU": firefox, "/LIB/LD.SO": loader,
         "/BIN/dependentlibs.list": manifest}


def add(name):
    if not re.fullmatch(r"[A-Za-z0-9_+.-]{1,63}", name) or name in (".", ".."):
        sys.exit(f"Invalid dependency name {name!r}")
    if name == loader.name:
        return
    path = firefox.parent / name
    target = "/BIN/" + name
    if not path.is_file():
        path = system / name
        target = "/LIB/" + name
    if target in files:
        return
    if not path.is_file():
        sys.exit(f"Missing runtime library {path}")
    files[target] = path
    scan(path)


def scan(path):
    # Inspect ELF metadata without executing programs or using ldd on the host.
    tags = subprocess.check_output(["readelf", "-dW", path], text=True,
                                   env=dict(os.environ, LC_ALL="C"))
    for name in re.findall(r"\(NEEDED\).*?\[(.*?)\]", tags):
        add(name)


scan(firefox)
for name in manifest.read_text().splitlines():
    add(name.strip())
if "/BIN/libxul.so" not in files:
    sys.exit("Expected a Firefox ESR installation with libxul.so")
subprocess.run(["mmd", "-i", image, "::LIB"], check=True)
if os.environ.get("FIREFOX_GUI") == "1":
    subprocess.run(["mmd", "-i", image, "::BIN/browser"], check=True)
    for resource in ("application.ini", "platform.ini", "omni.ja", "browser/omni.ja"):
        files["/BIN/" + resource] = firefox.parent / resource
for target, path in files.items():
    subprocess.run(["mcopy", "-oi", image, path, "::" + target], check=True)
print(f"Installed {len(files)} local Firefox runtime files in {image}")
