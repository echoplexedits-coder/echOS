# EchOS Next Generation Plan

## Baseline

- **Branch**: `freebuff/dffd06c3af4d943b3878429a`
- **Commit**: `011d75a` (Distribution release)
- **Version**: 0.3 (Milestone 18)
- **ISO**: `dist/echos.iso` (5,128,192 bytes, SHA-256: `5c0e5e88c3796f40d43db3ff222d9b881e1a2451c020795772e6f2d6f48a9323`)

## Existing Architecture Summary

### Kernel
- x86_64 freestanding, 36 C files + 7 assembly files
- 51 syscalls (0-50), 37 user programs
- Ring-3 user processes with per-process address spaces
- Virtual memory: 4-level paging, copy-on-write, mmap/munmap/mprotect
- Scheduler: preemptive round-robin, priorities, blocking sleep, wait channels
- Signals: pending set, masks, validated handler frames, SIGRETURN
- Sessions, process groups, TTY, job control
- 37 native user programs

### Drivers
- PCI: config mechanism #1, full bus/slot/function enumeration, class/subclass, find by class
- ACPI: RSDP discovery, RSDT/XSDT, MADT (CPU/IO APIC), MCFG (ECAM)
- AHCI: SATA controller, READ/WRITE DMA, LBA28/LBA48
- PS/2: keyboard (set 1 decode, US layout), mouse (3/4-byte packets, wheel)
- Block device: registry, 512-byte sector reads
- Console: framebuffer text (8x8 font, 2x scale), 32 bpp RGB

### Filesystem
- VFS: mount table, path resolution, node read API, directory iteration
- FAT32: BPB parsing, FAT chain walk, 8.3 + LFN, create/write/append/truncate/delete
- Atomic O_APPEND, failure-safe truncation, mount validation

### Memory
- PMM: bitmap frame allocator, reference counting, audit
- VMM: 4-level paging, HHDM, device MMIO window, per-process spaces
- Heap: boundary-tag allocator, page-backed, coalescing

### Userland
- Freestanding runtime (no libc), 37 static ELF64 programs
- Shell with quotes, pipelines, redirection, job control
- Utilities: touch, mkdir, rm, cp, mv, ls, cat, ps, mem, uptime, etc.

### Tests
- BIOS boot: 219/219 checks
- UEFI boot: 219/219 checks
- Signal tests: 9/9 (JOBTEST, SESSIONTEST, SIGNALSTRESS fixed)
- Storage: STORAGETEST, APPENDTEST, PERSIST (unverified in this env)
- Exception, input, shell tests

## Dependency Graph

```
PCI BARs ──┬──► USB (xHCI) ──► USB HID ──► Input Abstraction
           │
           ├──► VirtIO-net ──► Network Stack ──► Network Utils
           │
           ├──► NVMe (future)
           │
           └──► Graphics (framebuffer already exists)
                  │
                  ├──► Window Server (user-space)
                  │      │
                  │      └──► Desktop Environment
                  │             │
                  │             └──► Native Applications
                  │
                  └──► Font rendering, double buffer, cursor

ACPI ──► I/O APIC ──► Interrupt routing ──► USB interrupts
     └──► MADT ──► SMP (future)

Filesystem ──► GPT partitioning ──► Multiple mounts
           └──► SquashFS (read-only) ──► ISO content

Package Manager ──► Offline repository ──► Network repository

User Management ──► File permissions ──► Login

Installer ──► Partitioning ──► Bootloader install ──► System copy

Recovery ──► Diagnostic shell ──► Filesystem repair
```

## Implementation Sequence

1. Phase 0: Audit (this document)
2. Phase 1: PCI BAR discovery + lspci utility
3. Phase 2: ACPI improvements (MADT entries, I/O APIC)
4. Phase 5: Graphics primitives (lines, blitting, font, cursor, double buffer)
5. Phase 11-12: VirtIO-net + network stack
6. Phase 14: GPT partition support
7. Phase 15: echopkg (basic)
8. Phase 17: User management (basic)
9. Phase 20: Content expansion
10. Phase 21: Build targets
11. Phase 25: Release

## Risks

- Networking stack is large; VirtIO-net requires DMA and interrupt handling
- USB xHCI is very complex; may be partially implemented
- Graphics server in user-space requires new syscalls and ABI
- ISO size growth requires actual content, not padding
- Physical hardware untestable in this environment

## Acceptance Criteria

- Each phase must have working code (not mocks)
- Each phase must be tested (QEMU or unit test)
- Documentation updated per phase
- Logical git commits per phase
- Final report distinguishes implemented/compiled/tested/verified
