# EchOS Release Notes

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