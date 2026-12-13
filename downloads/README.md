# echOS Live ISO

[Download echOS-Live.iso](https://github.com/echoplexedits-coder/echOS/raw/refs/heads/main/downloads/echOS-Live.iso)

Boot the ISO in an x86-64 VM with at least 512 MB RAM and standard VGA. BIOS and UEFI booting and folder creation were verified in QEMU with no hard disk attached.

Files and settings reset on reboot. Physical hardware compatibility remains untested.

Verify the download using SHA256SUMS. Rebuild with `make live-iso`.

Press **Ctrl+Space**, search for **Browser** and press **Enter**.
Enable VirtIO Ethernet and RDRAND for HTTPS. See the
[browser guide](../DESKTOP_USER_GUIDE.md#browser) for requirements and limits.

## VMware Workstation Pro

[Download the VMware package](https://raw.githubusercontent.com/echoplexedits-coder/echOS/main/downloads/echOS-VMware.zip).
Extract all files together, open `echOS.vmx` and power on the VM.
The package includes the same live ISO under the name `echOS-Web.iso`.
The configuration uses BIOS, one CPU and 1 GiB RAM. Networking is
disabled because echOS requires VirtIO Ethernet. This configuration
has not been boot-tested in VMware.
