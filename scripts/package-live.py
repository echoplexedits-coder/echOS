"""Package only the standard Live build, never the web-test trust store."""
from hashlib import sha256
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

root = Path(__file__).resolve().parents[1]
downloads = root / "downloads"
downloads.mkdir(exist_ok=True)
iso_name = "echOS-Live.iso"
bundle_name = "echOS-VMware.zip"
disc = "echOS-Web.iso"
image = (root / "build" / iso_name).read_bytes()
vmx = (root / "packaging/echOS.vmx").read_bytes()
if b"echOS test only" in image or b"web.test\0" in image:
    raise SystemExit("Refusing to ship a test build")
if f'ide1:0.fileName = "{disc}"'.encode() not in vmx:
    raise SystemExit("VM configuration references the wrong ISO")

digest = sha256(image).hexdigest()
with TemporaryDirectory(dir=downloads) as tmp:
    stage = Path(tmp)
    (stage / iso_name).write_bytes(image)
    bundle = stage / bundle_name
    with ZipFile(bundle, "w") as archive:
        for name, data in [
            ("echOS.vmx", vmx),
            (disc, image),
            (disc + ".sha256", f"{digest}  {disc}\n".encode()),
        ]:
            entry = ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
            entry.external_attr = 0o100644 << 16
            archive.writestr(entry, data, compress_type=ZIP_DEFLATED, compresslevel=9)
    with ZipFile(bundle) as archive:
        if archive.read(disc) != image or archive.testzip():
            raise SystemExit("VMware archive verification failed")
    checksums = f"{digest}  {iso_name}\n{sha256(bundle.read_bytes()).hexdigest()}  {bundle_name}\n"
    (stage / "SHA256SUMS").write_text(checksums, encoding="ascii")
    for name in [iso_name, bundle_name, "SHA256SUMS"]:
        (stage / name).replace(downloads / name)
    print(checksums, end="")
