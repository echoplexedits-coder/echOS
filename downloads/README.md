# echOS Live ISO

[Download echOS-Live.iso](https://github.com/echoplexedits-coder/echOS/raw/refs/heads/main/downloads/echOS-Live.iso)

Boot the ISO in an x86-64 VM with at least 512 MB RAM and standard VGA. BIOS and UEFI booting and folder creation were verified in QEMU with no hard disk attached.

Files and settings reset on reboot. Physical hardware compatibility remains untested.

Verify the download using SHA256SUMS. Rebuild with `make live-iso`.

This build includes shorter desktop animations, cached wallpaper and a
native text browser. Press **Ctrl+Space**, search for **Browser** and
press **Enter**. Use a VirtIO network adapter for plain HTTP. HTTPS and
JavaScript are unsupported. See the [browser guide](../DESKTOP_USER_GUIDE.md#browser).
