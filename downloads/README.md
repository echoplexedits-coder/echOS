# echOS Live

## VMware Workstation Pro

[Download the VMware package](https://raw.githubusercontent.com/echoplexedits-coder/echOS/main/downloads/echOS-VMware.zip)

1. Extract the ZIP to a new folder. Keep the files together.
2. Open `echOS.vmx` in Workstation Pro and power on the VM.
3. Press **Ctrl+Space**, type **Browser** and press **Enter**. The browser shows the adapter and IP address on its start page. The **Browser guide** tile works offline.

The VM uses BIOS, one CPU, 1 GiB of RAM, and an Intel E1000 adapter connected to NAT. The included `echOS-Web.iso` is identical to the standalone Live image. Use **Settings → Network** to check the DHCP lease and DNS server. If the adapter is disconnected, enable **Connect at power on** and restart the guest. The supported VMware model is `e1000`. E1000e and VMXNET3 require different drivers.

The 82545EM adapter was tested in QEMU. VMware Workstation itself remains unverified.

## Standalone ISO

[Download echOS-Live.iso](https://github.com/echoplexedits-coder/echOS/raw/refs/heads/main/downloads/echOS-Live.iso)

Boot the ISO as a virtual optical disc on an x86-64 VM with standard VGA and at least 512 MiB of RAM. Both BIOS and UEFI boot in QEMU without an attached hard disk. Use legacy VirtIO Ethernet or Intel E1000 for networking. HTTPS needs RDRAND and a correct UTC clock. See the [browser guide](../DESKTOP_USER_GUIDE.md#browser) for limits.

**Files and settings reset on reboot.** Physical hardware remains untested.

Run `sha256sum -c SHA256SUMS` in this directory to verify both downloads. Run `make package-live` from the repository root to rebuild the Live ISO, VMware ZIP and checksums.

`make test-live-package` verifies the files in this directory, boots the bundled
disc with an emulated 82545EM in BIOS mode and starts the standalone ISO
with no NIC under UEFI. It needs the QEMU toolchain and Python with Pillow.
Screenshots and serial logs are saved under `build/package-test/`.
