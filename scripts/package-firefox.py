"""Bundle the local Firefox desktop image for a private VMware session."""
from hashlib import file_digest
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED

out = Path("build/firefox-run")
iso = out / "echOS-Live.iso"
disc = "echOS-Firefox.iso"
bundle = out / "echOS-Firefox-VMware.zip"
vmx = Path("packaging/echOS.vmx").read_text()
vmx = vmx.replace('"echOS Live"', '"echOS Firefox Runtime"')
vmx = vmx.replace('"echOS-Web.iso"', f'"{disc}"')
vmx = vmx.replace('memsize = "1024"', 'memsize = "1536"')
vmx = vmx.replace('ethernet0.present = "TRUE"', 'ethernet0.present = "FALSE"')
if f'ide1:0.fileName = "{disc}"' not in vmx or 'memsize = "1536"' not in vmx:
    raise SystemExit("Unexpected VMware template")

with iso.open("rb") as stream:
    digest = file_digest(stream, "sha256").hexdigest()
with ZipFile(bundle, "w", ZIP_DEFLATED, compresslevel=5) as archive:
    archive.write(iso, disc)
    archive.writestr("echOS-Firefox.vmx", vmx)
    archive.writestr(disc + ".sha256", f"{digest}  {disc}\n")
    archive.writestr("README.txt", """echOS private Firefox runtime test

Extract the complete archive. Open echOS-Firefox.vmx in VMware Workstation
and start the VM. The CPU must expose RDRAND to the guest.

Press Ctrl+Space, type Terminal, press Enter and run firefox --version.
The output comes from Firefox itself. Initial loading can take several
seconds. The graphical Firefox window and web browsing in Firefox remain
unsupported. Use the built-in Browser for the offline guide.

This private test contains third-party runtime files from the local
installation. Keep it separate from the standard echOS Live downloads.
""")
with ZipFile(bundle) as archive, archive.open(disc) as stream:
    if file_digest(stream, "sha256").hexdigest() != digest or archive.testzip():
        raise SystemExit("Firefox VMware archive failed verification")
print(f"Verified private bundle {bundle}")
