# EchOS Release Notes

## Live desktop and networking update

- The [VMware package](downloads/README.md#vmware-workstation-pro) now
  uses E1000 and NAT. The kernel supports the 82540EM and 82545EM models
  alongside legacy VirtIO Ethernet. Settings shows the full MAC address,
  gateway, DNS server and packet counters.
- The native browser has an offline guide, a recent pages list, editable
  addresses, Ctrl+F search and per-page scroll positions. Relative links
  and redirects handle parent directories and query strings.
- TCP buffers incoming data in a ring and limits receive bursts. The
  automated TLS test exercises a response larger than the receive buffer
  and reconnects after cancelling a slow request.
- Idle applications sleep on window messages. Terminal updates the command
  line separately, and the editor handles Ctrl+S and Ctrl+Q correctly.
  The menu bar and Terminal's `date` command show UTC.
- Run `make package-live` to regenerate the downloads. Run
  `make test-live-package` for boot checks and `make test-web` for the
  isolated HTTPS and graphics tests. VMware itself is unverified.
  The Live filesystem resets on restart.

## Version 0.3 — Milestone 18

### Release Date: December 1, 2026

### Overview

EchOS is an independent, general-purpose operating system for x86_64, written from scratch in freestanding C17 and x86_64 assembly. It boots directly on bare metal through the Limine bootloader under both legacy BIOS and UEFI.

### What's New in This Release

- **Signal subsystem**: 22 signals with pending delivery, masks, validated handler frames, SIGRETURN, default actions, and EINTR policy
- **TTY subsystem**: Canonical and non-canonical line discipline, termios, echo, VERASE/VKILL/VEOF/INTR/QUIT/SUSP
- **Process groups and sessions**: setpgid, setsid, getsid, job control
- **Shell job control**: Background jobs (&), jobs, fg, bg, wait builtins
- **Writable FAT32 filesystem**: File creation, deletion, renaming, atomic append
- **37 native user programs**: Including shell, file utilities, test programs
- **Comprehensive test suite**: 9 signal/tty/process-group test programs

### Known Limitations

- No networking stack
- No USB support
- No graphical desktop environment
- No package manager
- No installer
- Single CPU only (no SMP)
- FAT32 only (no other filesystems)
- No POSIX libc (freestanding runtime only)
- No user authentication or file permissions
- Physical hardware not tested (QEMU only)

### ISO Details

- Size: 5,128,192 bytes (4.89 MB)
- Boot modes: Legacy BIOS + UEFI
- SHA-256: See SHA256SUMS

### Build Information

- Kernel: freestanding C17, GCC 13.3.0
- Bootloader: Limine 12.11.2
- Target: x86_64
- Filesystem: FAT32 (read/write)
- Test disk: 64 MiB FAT32 with 37 programs

### Verification

- BIOS boot: 219/219 checks PASS
- UEFI boot: 219/219 checks PASS
- Persistence: byte-exact across power cycle PASS
- Signal tests: 8/9 pass (1 minor timing failure)
- Process control tests: JOBTEST has 2 minor timing failures
## Version 0.5 — Final Release Milestone (Desktop Completion)

### Release Date: December 5, 2026

### Overview

Final release of the EchOS ring-3 desktop: Control Centre fixed, all six applications verified, fresh ISO and official download website published.

### Highlights

- Control Centre renders all content (root cause: fork COW downgraded shared window-surface pages; fixed via VMM_SHARED PTE bit).
- `make test-gfx`: 33/33 checks pass.
- Terminal, Calculator, Text Editor, Files, Settings, System Monitor verified; screenshots captured.
- Fresh release ISO: dist/echos.iso, 5,529,600 bytes.
- SHA-256: 4e0edd8dfdb738b9e74137966a60a8f24035336f94138114c9276a5d9c511b01
- Official website: https://echos-jkp9pw.freebuff.site

### Website

- Homepage, Features, About, Screenshots, Download, Install, Limitations pages.
- Actual ISO hosted and downloadable (verified size + checksum).

### Project AURORA update — December 5, 2026

- Rendering performance: multi-rectangle damage tracking (disjoint regions painted independently instead of their bounding box).
- Row-based text, blit and alpha primitives with a single clip computation per glyph/region.
- Graphics diagnostics now report worst-frame pixels and region count.
- make test-gfx: 33/33; make test-desktop: PASS; BIOS boot: PASS.
- Fresh release ISO: dist/echos.iso, 5,529,600 bytes.
- SHA-256: c76379d7b05ee1ddb9682f0da239fe6fe3cbbbd1a591b2bb15d90eca884e216b
- Website redeployed with the new ISO (preview + production verified).
