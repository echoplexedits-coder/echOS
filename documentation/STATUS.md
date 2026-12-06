# EchOS — development dashboard

Last updated: 2026-12-05
Version: 0.5.1 (Project AURORA: rendering and damage-tracking improvements)
Current milestone: **20 — user-space graphics architecture** (the graphics
server, the desktop shell and three GUI applications are ring 3 programs; the
kernel keeps only shared-memory objects, message queues, the screen mapping
and drained PS/2 input). The kernel and all 49 user programs compile and
link warning-free. The new work is **TESTED in QEMU (BIOS)**: the boot
self-test runs on both firmwares and reports the four new mechanisms, and
`make test-gfx` boots the graphics entry, injects mouse and keyboard input
through the QEMU monitor, compares real 1280x800 screendumps and asserts the
serial log (three applications, close box, force quit, kernel cleanup). The
Milestone 19 desktop remains as boot entry 6 (recovery console).

This environment does have the full toolchain (`gcc`, `xorriso`, `mtools`,
`qemu-system-x86_64` under `~/.echos-tools`), so the toolchain claim in
earlier versions of this file was wrong. In this session the baseline was
re-measured: `make kernel`, `make user`, `make iso`, `make testdisk` and
`scripts/boot-test.sh bios` all pass, and `make test-desktop` passes. The
other suites (exceptions, input, shell, signals, jobs, storage, persistence,
network) were **not re-run in this session**; their last recorded result is
kept below and is not a claim about the current tree.

Milestone 16 (filesystem integrity, storage reliability and kernel hardening)
remains complete: atomic `O_APPEND`, failure-safe FAT32 truncation ordering,
hardened volume geometry, LBA28/LBA48 selection in AHCI, and the storage
regression scripts. Its live suites are likewise unverified here.

Status vocabulary: `NOT STARTED`, `IN DEVELOPMENT`, `IMPLEMENTED`,
`TESTED` (covered by an automated or scripted test), `VERIFIED ON HARDWARE`.

## Milestones

| # | Milestone | Status |
| --- | --- | --- |
| 1 | Development environment, source tree, linker script, Makefile, ISO | TESTED |
| 2 | Bootable kernel: Limine entry, ELF64, hybrid BIOS/UEFI ISO, QEMU boot | TESTED (QEMU only) |
| 3 | Kernel foundations: GDT/TSS, IDT, exceptions, PIC/APIC, PIT timer | TESTED (QEMU only) |
| 4 | Memory management: frame allocator, VMM, own page tables | TESTED (QEMU only) |
| 5 | Hardware: kernel heap, PCI, ACPI, PS/2 keyboard and mouse | TESTED (QEMU only) |
| 6 | Storage: block devices, AHCI, FAT32, VFS (writable) | TESTED (QEMU only) |
| 7 | Processes: threads, scheduler, context switch, user mode, syscalls | TESTED (QEMU only) — preemptive round-robin, blocking sleep, reaping, contained ring 3 faults |
| 8 | Native user mode: ELF64 loader, user runtime, applications, descriptors | TESTED (QEMU only) — static ELF64 programs loaded from `/BIN`, per-process descriptor tables, leak-tested process lifecycle |
| 9 | Process lifecycle, IPC and shell: process table, fork/exec/wait, pipes, console input, directory iteration, user-space shell | TESTED (QEMU only) — 89 processes in a boot, blocking pipes and console reads, 16 applications, an interactive shell driven through the QEMU monitor, every counter back at baseline after 3 churn rounds |
| 10 | Userspace: C library, file manager, editor, job control | NOT STARTED (a freestanding runtime and a working shell exist) |
| 11 | Desktop: graphics, window manager, taskbar, applications | NOT STARTED |
| 12 | Advanced hardware: USB, NVMe, networking, audio, power management | PARTIAL: VirtIO-net verified on the wire (DHCP, ARP, ICMP, UDP, DNS, minimal TCP); USB, NVMe, audio and power management not started |
| 13 | Release: stability, security review, real hardware validation | NOT STARTED |
| 14 | Shell, pipeline and descriptor integrity audit: parser edge cases, pipeline ownership and cleanup, `dup2` accounting, scheduler ready-queue invariant | TESTED (QEMU, BIOS + UEFI) — 74 clean exits, 27 printed refusals, 4-stage pipelines, a `dup2` self-test inside PIPETEST, 40 interactive shell checks |
| 15 | Writable storage: AHCI write path, FAT32 mutation, VFS write semantics, shell `>`/`>>`, user utilities | COMPILED + STORAGE SUITE WRITTEN; live QEMU run UNVERIFIED in this environment |
| 16 | Filesystem integrity and storage reliability: atomic append, failure-safe truncation, mount validation, LBA28/48, append/truncation tests, persistence harness | COMPILED, warning-free; `STORAGETEST`/`APPENDTEST`/persistence wired; live execution not re-run this session |
| 19 | Graphics and desktop: surfaces, rasterisers, blending, clipping, text, window manager (z-order, focus, decorations, damage, partial present), panel, launcher, three applications, save-under cursor | TESTED (QEMU, BIOS): 72 boot self-test checks pass on both firmwares; `make test-desktop` injects real mouse/keyboard input and compares real 1280x800 screendumps (9 serial reports, 12 pixel checks). **Retained as entry 6, the recovery console**; the window system moved to ring 3 in Milestone 20 |
| 20 | User-space graphics architecture: ring 3 graphics server, `ECHOS_GFX_*` protocol, shared-memory objects, per-process message queues, one screen mapping, drained PS/2 input, compositor, window manager, close/maximise/force-quit, kernel exit notifications, user-space desktop shell, client toolkit, System Monitor, Files and Settings | TESTED (QEMU, BIOS): `make test-gfx` boots entry 7 and asserts 21 serial reports, 7 pixel checks and 6 application/window/cleanup checks; `make test-desktop` and `make test-exceptions` still pass (regression) |

## Milestone 19 — graphics engine, window manager and desktop

Status: `TESTED (QEMU, BIOS)` for composition, z-order, focus, the launcher
and mouse/keyboard input. Full detail, contracts and limitations live in
[GRAPHICS_DESKTOP.md](GRAPHICS_DESKTOP.md).

| Component | Status | Evidence |
| --- | --- | --- |
| Surfaces: heap-owned and wrapped, stride, clipping invariant | TESTED | `gfx_surface_create/wrap/destroy`; clipping checks in the boot self-test |
| Rasterisers: rect, alpha rect, gradients, outline, rounded rect, line, disc | TESTED | exact pixel checks for every primitive at every boot |
| Source-over blend with rounding to nearest | TESTED | `gfx_blend(0x0000FF, 0xFF0000, 128) == 0x80007F` |
| Integer square root (rounded corners, discs) | TESTED | `gfx_isqrt(16) == 4`, `gfx_isqrt(7) == 2` in the boot checks |
| 8x8 bitmap text at integer scale, transparent and solid background | TESTED | `A` glyph columns asserted, `gfx_text_width("AB",2) == 32` |
| Blit, alpha blit and region blit | TESTED | region blit edge checks in the boot self-test |
| Window manager: open, close, raise, focus, focus-next, move, resize, minimise, maximise | TESTED | z-order pixel at an overlap point, focus fallback, move clamping; UI drives focus and raise |
| Decorations: border, title bar, title text, close/maximise buttons, alpha shadow | TESTED | drawn every frame; the screendump shows them and the test clicks the buttons' taskbar paths |
| Damage accumulation and partial presentation | TESTED | present copies exactly 100 pixels, leaves the rest white, second present draws nothing |
| Wallpaper gradient that is a pure function of the row | TESTED | a 10-row repair equals the same rows of a full paint (this caught a real bug: the first version interpolated over the damaged rectangle) |
| Panel: start button, taskbar per application, network indicator, PIT uptime | TESTED | panel pixel at (600,8) in the screendump; `NO NET` shown when no link exists |
| Launcher: open/close, hover, item launch | TESTED | launcher pixel appears after the click and is gone after the second click |
| Applications: System Monitor, Files, About EchOS | TESTED | screendump shows live uptime, ticks, heap, process/syscall counts and the real FAT32 root listing |
| Cursor with save-under | TESTED | white cursor pixels at the centre of the boot frame; no trail (restore before every compose) |
| Input: PS/2 mouse move/click/drag, Tab and Escape | TESTED | injected through the QEMU monitor; `click at`, `focus ->` and `key Tab ->` reports asserted |
| Framebuffer console detach in desktop mode | TESTED | `console_detach_framebuffer()`; kernel logs continue on COM1 only |
| Desktop entry `echos.desktop=1` (Limine entry 6) | TESTED | `make test-desktop` boots it and never enters it on a normal boot |

## Components

| Component | Status | Evidence |
| --- | --- | --- |
| Toolchain detection (cross gcc or host gcc freestanding) | TESTED | `make toolchain`, kernel builds |
| Limine fetch, checksum pinning, host tool build | TESTED | `scripts/fetch-limine.sh` runs in `make tools` |
| Limine base revision validation | TESTED | boot tests fail if the check regresses |
| Limine request handling (bootloader, firmware, memmap, HHDM, framebuffer, exec address, cmdline, RSDP) | TESTED | boot report printed from real values in both firmware tests |
| Limine structures reserved in the frame allocator (responses, arrays, strings) | TESTED | `Bootinfo : 34/48 structures reserved`, physical addresses derived from the HHDM |
| ELF64 higher-half kernel image with 3 PT_LOAD segments | TESTED | `readelf -l build/echos.elf`, boots under both firmwares |
| x86_64 entry stub + kernel stack | TESTED | `kernel/arch/x86_64/entry.S` |
| Polled COM1 serial logging | TESTED | serial logs captured by all boot tests |
| Framebuffer text console (8x8 font, 2x scale) | TESTED (visual) | framebuffer screenshot of a running guest |
| `kprintf` formatting | TESTED | banner and boot report render correctly |
| Panic handler | TESTED | exercised by the page-fault self-test |
| GDT (kernel/user segments) | TESTED | boots after `lgdt` + CS/DS reload, both firmwares |
| TSS with RSP0 and double-fault IST1 | IMPLEMENTED | loaded with `ltr`, values printed in the boot report; IST stack not exercised yet |
| IDT, 256 vectors | TESTED | timer IRQ0 delivered through vector 32 |
| Exception handlers 0-31 | TESTED (page fault) | `make test-exceptions`: vector 14 + CR2 + error decode + clean panic |
| Unexpected vectors 48-254 (own stub per vector) | TESTED | `make test`: `int $48` reports vector 48 and panics |
| APIC spurious vector 255 | TESTED | counted separately; `Spurious IRQ: 0` reported after 100 ticks |
| Double-fault handler on IST1 | IMPLEMENTED | gate installed with IST1; deliberately not triggered (would need a corrupted kernel stack) |
| Page-fault reporting (CR2, P/W/U decode) | TESTED | `tests/expected/exceptions.txt` |
| PIC remap to 0x20-0x2F, IRQ0 unmasked | TESTED | `PIC` line + IRQ0 delivery; QEMU `info pic` showed `irq_base=20 imr=fe` |
| Local APIC enable, virtual wire (LINT0 ExtINT) | TESTED | required for PIC delivery; APIC now reached through the VMM device window |
| PIT channel 0 at 100 Hz | TESTED | `Timer ticks : 101 at 100 Hz`, tick counts range-checked by the test |
| Preemptive interrupt path (STI, ISR, EOI) | TESTED | 100 ticks received while the kernel idles in `hlt` |
| Physical frame allocator (4 KiB bitmap from the Limine memmap) | TESTED | `PMM : 130936 frames total, ...`, allocation/free round trip in `VMM test` |
| Page-table frames come from the frame allocator | TESTED | `VMM : ... (13 tables ...)`, all taken at runtime |
| Own 4-level page tables (built, then loaded into CR3) | TESTED | every boot continues on CR3 `0x100000`; timer and console still work afterwards |
| Kernel mapping with per-section permissions (text RX, rodata R, data RW) | IMPLEMENTED | linker symbols used by the VMM; not probed with a deliberate write to rodata |
| NX (EFER.NXE) with non-executable data/rodata/HHDM | IMPLEMENTED | `NX on` reported; no deliberate execute attempt from a data page |
| HHDM direct map of RAM (2 MiB pages, 4 KiB edges) | TESTED | kernel keeps using Limine response structures and the boot report after `vmm_activate()` |
| Device MMIO window (uncached virtual mappings) | TESTED | local APIC and framebuffer both mapped through it; interrupts still arrive |
| Bootstrap MMIO mapping (Milestone 3, static 2 MiB) | RETIRED | deleted; replaced by `vmm_map_mmio()` |
| `make iso` hybrid El Torito BIOS+UEFI ISO | TESTED | `xorriso -report_el_torito`, both QEMU boots |
| `make test` (BIOS + UEFI + two handler self-tests) | TESTED | `build/serial-{bios,uefi,exceptions,unexpected-vector}.log` |
| Kernel heap (boundary-tag blocks, page-backed, coalescing) | TESTED | `Heap test : read back OK, 65488 bytes free of 65536 mapped`; alloc/write/free/reuse checked at boot |
| ACPI RSDP/XSDT/RSDT discovery with checksums | TESTED | BIOS: RSDP rev 0 RSDT 5 tables; UEFI: RSDP rev 2 XSDT 6 tables |
| ACPI MADT parsing (CPU count, enabled CPUs, I/O APIC) | TESTED | `ACPI APIC : 1 CPU(s), 1 enabled, 1 I/O APIC` on both firmwares |
| ACPI MCFG parsing (ECAM base, segments) | IMPLEMENTED | dumped at boot; ECAM not used by a driver yet |
| PCI configuration space, full bus/slot/function enumeration | TESTED | `PCI : 6 devices on 1 bus(es)` on both firmwares |
| PS/2 controller (self-test, config, clocks, translation) | TESTED | `PS/2 : controller OK, keyboard present, mouse present (wheel)` |
| PS/2 keyboard (set 1 decode, modifiers, US layout, event queue) | TESTED | QEMU `sendkey` injection: `key 'a' down`, `key 'B' down` |
| PS/2 mouse (3/4-byte packets, wheel, buttons, event queue) | TESTED | QEMU `mouse_move`/`mouse_button`: `buttons=0x1` and release observed |
| IRQ1/IRQ12 delivery through the PIC (incl. IRQ2 cascade) | TESTED | `make test-input` boots entry 4 and injects real events |
| PS/2 driver self-test (synthetic scancodes, mouse packet) | TESTED | `PS/2 test : scancode translation and mouse packet decode OK` |
| Block device layer (registry + 512-byte sector reads) | TESTED | AHCI disk registered as `sda`, read by FAT32 |
| AHCI SATA controller (PCI class 01.06, ABAR, port bring-up, IDENTIFY) | TESTED | `AHCI : HBA rev 1.0 ..., 6 ports, 1 SATA disk(s)`; `Disk : QEMU HARDDISK, 131072 sectors` |
| AHCI READ DMA EXT sector reads (polled, one command at a time) | TESTED | every FAT32 sector read during the boot-time file check |
| FAT32 BPB parsing, FAT chain walk, 8.3 directory lookup, file reads | TESTED | `FAT32 : volume ECHOS, 512-byte sectors, 512-byte clusters`; file contents matched |
| FAT32 long file names (checksum-validated `0x0F` chains) | TESTED | `/BIN/FAULTTEST.ELF` is found through its long name; on disk it is `FAULTT~1.ELF`, and no other file in `/BIN` needs one |
| VFS mount table, path resolution, node read API | TESTED | `VFS test : /HELLO.TXT 27 bytes, contents match` |
| FAT32 test disk + QEMU attachment (`make testdisk`) | TESTED | 64 MiB image built with mtools, attached as an AHCI disk in every boot test |
| Scheduler, threads, context switching | TESTED | `Scheduler : 3 threads created, 3 ready, 10-tick slice, preemptive`; two spinner threads that never yield still interleave, and one sleeper blocks and wakes, on both firmwares |
| Preemptive round-robin (IRQ0 slice) | TESTED | the boot test requires `Thread 1 : iteration 0` to precede `Thread 0 : done`, which a cooperative scheduler cannot produce |
| Context switch (callee-saved registers + RFLAGS) | TESTED | `kernel/sched/context_switch.S`; threads created inside the timer handler start with interrupts enabled |
| Blocking sleep (`thread_sleep_ms`) | TESTED | 40 ms at 100 Hz wakes after 4-5 ticks on both firmwares; the boot test requires 3-8 ticks |
| Thread reaping (dead stacks freed) | TESTED | `Scheduler : all threads finished, 3 created, 3 reaped, 0 ready` then `thread stacks reclaimed, heap back to 192 bytes`; the kernel panics unless `heap_used_bytes()` returns to the value captured before the first thread was created, so one leaked 8 KiB stack fails the boot test |
| Wait channels (`scheduler_block` / `scheduler_wake_all`) | TESTED | `waitpid`, pipe reads/writes and console reads block on channels; `0 blocked threads` is asserted at the end of the boot, and WAITTEST measures a 12-tick blocking wait rather than a spin |
| Process table, PIDs, parents and children | TESTED | 32 slots, monotonic PIDs, parent index and children mask; `89 processes created`, `exits + faults == created` asserted by the kernel, `getppid` checked by FORKTEST and EXECTEST |
| Process state machine | TESTED | `CREATED/READY/RUNNING/BLOCKED/ZOMBIE/REAPED` with `process_transition()` panicking on an illegal edge; PROCESSTEST reads BLOCKED for its waiting parent while the child runs |
| Eager `fork` with a private address space | TESTED | `FORKTEST: parent sees child pid 24, page still 100`, `child pid 24 ppid 23, page 100 -> 999`, then `3 children forked and collected, memory private, statuses intact`; `vmm_space_clone` copies each user page |
| Transactional `exec` | TESTED | `EXECTEST` refuses a missing path (2), a directory (21), a non-ELF (8) and a relative path, keeps running after each, then `exec kept pid 31 and ppid 28` |
| `waitpid`, zombie collection and orphans | TESTED | `WAITTEST: blocking wait collected pid 34 after 12 ticks, status 33`, `collected the zombie child 35 with status 7`, `ECHILD` for a stale PID; `ORPHANTEST: child 47 finished after the parent exited` |
| Pipes (1024-byte ring, blocking both ways, EOF, EPIPE) | TESTED | `PIPETEST: 2000 bytes through a 1024-byte pipe, blocking both ways`, plus ordering, partial reads, EOF and `EPIPE`; `0 pipes` after each round |
| Console input path (PS/2 → queue → line assembly → `read`) | TESTED | `make test-input` observes real IRQ1 events; `make test-shell` types two lines into INPUTTEST, which blocks until each arrives and asserts both contents |
| Directory iteration (`opendir`/`readdir`) | TESTED | `DIRTEST: root has 5 entries`, `/BIN has 19 entries`, nested `DEEP.TXT (27 bytes)` and every error path; `Dir check` repeats it from the kernel |
| Process information syscall (`getinfo`) | TESTED | `PROCESSTEST: child sees 2 processes, parent blocked`; only PID/PPID/state/status/name leave the kernel, never a pointer |
| Native user-space shell (`SHELL.ELF`) | TESTED | `make test-shell` types 13 commands through the QEMU monitor and checks each command's real output, exit status 0 and a clean session end |
| External command execution (`fork` + `exec` + `waitpid` + PATH) | TESTED | `hello` in the shell prints HELLO's own ring 3 banner and exits 0; `nosuchcommand` prints `cannot execute (2)` and the shell propagates status 127 |
| Kernel critical sections (heap, `kprintf`) | IMPLEMENTED | interrupts disabled around list updates; the timer is the only source of asynchrony on one CPU |
| Ring 3 user mode (`iretq` into CPL 3, entry point and stack from the process) | TESTED | sixteen native programs print their own output from ring 3 on both firmwares |
| Per-process address space (fresh PML4 with a copy of kernel entries 256-511) | TESTED | two copies of `SPINNER.ELF` report the same virtual page (`0x400184`) and the same stack address translating to different frames (`Isolation : 2 spaces, ...`), asserted pairwise in the kernel before either starts |
| ELF64 `ET_EXEC` loader (validate, map segments, permissions, NX, BSS) | TESTED | 32 malformed images rejected with their documented status and 3 valid layouts mapped with the expected permissions at every boot; `ELF test : 32 invalid images rejected, 3 valid images loaded` |
| ELF loading from the VFS (path → document → source callback) | TESTED | `Process 1 : /BIN/HELLO.ELF, cr3 0x...`, and the five rejection fixtures (`/BIN/MISSING.ELF`, `/`, `/BIN/NOTELF.TXT`, `/BIN/BADTRUNC.ELF`, `/BIN/BADSEG.ELF`) |
| Initial user stack (`argc`, `argv`, `envp`, `auxv`, 16-byte alignment) | TESTED | `ARGVTEST: argc = 3`, three `env` values, `getenv("PATH") = /BIN`, `auxv AT_PHNUM = 3 AT_PHENT = 56`, addresses inside the stack page |
| Per-process descriptor table (stdin/stdout/stderr, open/read/close) | TESTED | `FILETEST: opened /HELLO.TXT`, `read EchOS FAT32 read-only test`, `total bytes 27`, plus `-EBADF`, `-ENOENT` and `-ENOTSUP` refusals |
| `int 0x80` syscall gate (DPL 3) + 19-call dispatch | TESTED | `Syscalls : 83 exit, 9 open, 150 read, 50 close, 38 getpid, 28 rejected, 3253 write, 4266 total, 456 getticks` on both firmwares |
| Syscall argument and pointer validation (`vmm_space_user_range`, CR3 check) | TESTED | bad descriptors, missing paths, write opens and unknown syscall 999 are all refused with their documented codes; no user pointer is dereferenced before it is validated |
| Preemption of a ring-3 thread (TSS.RSP0 stack switch, CR3 switch, resume) | TESTED | both spinners stay in ring 3 for 20+ ticks on a 10-tick slice (`exited with code 0 after 23 ticks`); the boot test requires at least 10 |
| Containment of a ring 3 fault (process killed, kernel continues) | TESTED | FAULTTEST writes unmapped `0x1000`: `User fault : thread "faulttest" killed by Page fault`, then five more from the churn loop, and the boot continues |
| Process lifecycle (create → run → exit/fault → reap → release) | TESTED | `User test : 89 processes created, 83 reaped cleanly, 6 killed by their own fault, 29 refused` and `92 threads created, 92 reaped` |
| Stress and leak test (10 loads, 5 faults, 15 refusals, 3 churn rounds) | TESTED | `Lifecycle : 3 churn rounds, 27 processes, 0 leaked spaces, frames, pipes, descriptors or heap`; `User test : ... heap back to 192 bytes, 0 spaces, 0 frames, 0 open fds, 0 pipes, 0 blocked threads` — the boot test requires those lines verbatim |
| Sleep and yield (`SYS_SLEEP`, `SYS_YIELD`) | TESTED | `SLEEPTEST: sleep_ticks(0) returned after 0 ticks`, `sleep_ms(50) took 5 ticks`, rounding and wake order checked |
| Shared memory and message-passing IPC | NOT STARTED | pipes are the only IPC |
| Driver: network (VirtIO-net legacy) | TESTED | boot `NETTEST` report + `scripts/test-network.sh bios`; DHCP lease, ARP, ICMP, UDP echo, DNS A record, TCP ESTABLISHED/TIME-WAIT |
| Drivers: NVMe, USB, audio | NOT STARTED | |
| Userspace: libc, file manager, editor, desktop, packaging | NOT STARTED | the freestanding runtime, 16 applications and a working shell exist; there is no POSIX libc, no editor and no desktop |

## Build and test status

| Check | Result |
| --- | --- |
| `make kernel` (GCC 13.3.0, `-ffreestanding`) | PASS |
| `make iso` (xorriso 1.5.6, Limine 12.11.2) | PASS |
| `scripts/boot-test.sh bios` (QEMU 8.2.2, SeaBIOS) | PASS — page tables, heap, ACPI, PCI, AHCI+FAT32 file read, 101 ticks @ 100 Hz |
| `scripts/boot-test.sh uefi` (QEMU 8.2.2, OVMF 2024.02) | PASS — page tables, heap, ACPI, PCI, AHCI+FAT32 file read, 101 ticks @ 100 Hz |
| `scripts/test-exceptions.sh` (page-fault handler) | PASS |
| `scripts/test-exceptions.sh` (unexpected vector 48) | PASS |
| `scripts/test-input.sh` (PS/2 keyboard + mouse via QEMU monitor) | PASS — IRQ1/IRQ12 events observed |
| `scripts/test-shell.sh` (interactive shell typed via QEMU monitor) | PASS — 19 command markers, exit status 0, no panic |
| `scripts/mk-testdisk.sh` (64 MiB FAT32 with /HELLO.TXT, 16 ELF programs, 3 fixtures, nested directories) | PASS — built with mformat/mcopy |
| `scripts/build-user.sh` (16 static ELF64 programs, readelf-validated) | PASS — `built 16 user programs in build/user/bin` |
| scheduler assertions inside both boot tests | PASS — interleaving order, sleep duration, reap count |
| user-mode assertions inside both boot tests | PASS — ELF self-test before the first load, all sixteen applications in order, 55 code-0 exits out of 83, exit status 7 read back, 6 contained ring 3 faults, 13 printed refusals with exact codes, 20+ ticks in ring 3 per spinner, 3 lifecycle churn rounds and a `Lifecycle`/`Churn` line with every counter at baseline |
| Physical hardware boot | NOT TESTED |
| Secure Boot | NOT SUPPORTED |

## Known bugs and limitations

- The frame bitmap covers the first 64 GiB of physical address space. Memory
  above that would be ignored (the limit is a documented constant, not a
  silent wrap).
- Only 4-level paging is implemented. If firmware hands the kernel 5-level
  paging (CR4.LA57), `vmm_init()` refuses and the kernel panics instead of
  running on tables it does not understand.
- The heap is a fixed 512 MiB virtual range starting at `0xffffffffa0000000`,
  grown in 64 KiB chunks. It never returns pages to the frame allocator, has
  no per-CPU caches or locking (the kernel is still single-CPU with
  interrupts off during allocation), and a double free panics.
- There is no demand paging: every user page is mapped up front and a touch
  of an unmapped page is a fault (in ring 3 that kills the process, see below).
- A user address space is a fresh PML4 that *shares* the kernel's lower-level
  tables for entries 256-511. Nothing may therefore allocate a new PDPT or PD
  frame for the kernel half after the first space is cloned, which is why the
  kernel half is mapped before any process exists. Kernel mappings made later
  into existing tables (the heap does this) are visible everywhere.
- User mappings are 4 KiB and take their addresses from the ELF: the linked
  programs load at `0x400000`, and the stack is a fully mapped 16 KiB window
  ending at `0x7FFFFFFFF000`, of which the builder may spend at most 12 KiB on
  startup data. Below the window nothing is mapped, which is what makes stack
  overflow a fault. There is no ASLR, no guard page and no way to grow a
  mapping after creation.
- `fork` copies every user page eagerly; there is no copy-on-write, so a large
  process doubles its memory for as long as both copies live. Shared memory and
  message queues do not exist; pipes are the only IPC.
- Page-table frames are never returned to the allocator (there is no unmap of
  whole subtrees yet), and `vmm_unmap_page()` frees the mapping, not the
  mapped frame.
- The HHDM covers RAM regions from the boot memory map only; MMIO apertures
  are mapped on demand in the device window.
- IRQ0, IRQ1, IRQ12 and the IRQ2 cascade are unmasked. Every other PIC line
  stays masked until its driver exists.
- The keyboard decodes the US layout only; there is no keymap table, no
  typematic-rate configuration and no numpad-digit decoding. Pause/Break is
  ignored. Key and mouse queues hold 64 events and drop (with a counter) when
  a consumer falls behind.
- Keyboard events feed the console line discipline and the user-space shell;
  there is still no window manager or mouse cursor, and the mouse queue has no
  consumer. The input test reads the trace log to prove the IRQ path end to
  end.
- Only PS/2 input is supported; USB HID keyboards and mice need a USB stack
  (Milestone 10).
- Storage: block devices, AHCI, FAT32, VFS (writable). FAT32 supports create,
  write, append, truncate, delete, directory mutation and shell output
  redirection (`>`, `>>`); utilities touch/mkdir/rm/cp/mv exist.
- **`O_APPEND` is atomic (Milestone 16).** The append position comes from the
  directory entry on disk, read under the filesystem spinlock, and the same
  lock covers the write and the metadata update. It is never taken from a
  descriptor's cached `node.size`, so two descriptors opened before either
  wrote cannot write to the same offset.
- **Truncation is failure-safe (Milestone 16).** The directory entry (new size
  and first cluster) is published *before* any cluster is freed. A failure
  after that point leaks clusters but never leaves a live file pointing at
  freed clusters. There is no journal; the guarantee is "leak, never dangle".
- **Mount validation is hardened (Milestone 16).** The BPB is rejected unless
  the total sector count and FAT area fit the device, the FAT has an entry for
  every cluster, the root cluster is a real data cluster, and a cluster fits
  the driver's static cluster buffer. A valid `0xAA55` signature is not
  treated as sufficient.
- **AHCI selects LBA28 or LBA48 (Milestone 16).** LBA48-capable drives use
  READ/WRITE DMA EXT (0x25/0x35); drives without 48-bit capacity use READ/WRITE
  DMA (0xC8/0xCA) with a 28-bit address and 8-bit count, and addresses beyond
  the device's range are rejected before a command is issued.
- **Reboot persistence is scripted but UNVERIFIED here.** `scripts/test-persist.sh`
  writes, powers the whole QEMU process off, records the image hash, boots the
  same image again, verifies every byte and `sync`s. QEMU, xorriso and mtools
  are absent from this environment, so it could not be executed; it must be run
  on a machine with those tools before persistence is claimed.
- FAT32 only; FAT12/FAT16 and exFAT are not recognised. Long file names are
  decoded for both lookups and `readdir` (checksum-validated); a name too long
  for the ABI entry is truncated, not silently guessed. The test volume uses
  512-byte clusters; clusters above 32 KiB are rejected.
- AHCI is polled, issues one command per sector and supports a single SATA
  disk per boot (up to four are recorded). There is no port multiplier, NCQ,
  hotplug or interrupt-driven completion, and ATAPI devices are skipped.
- No partition-table parsing: the test image is a whole-disk FAT32 "superfloppy".
- No timestamps or attributes exposed through the VFS beyond basic read/write.
- One filesystem mounted at `/`.
- The scheduler is single-CPU: priorities are a linear scan of the ready
  queue (0–31, default 16) with round-robin among equals. There is no CPU
  affinity, no per-CPU state and no SMP support. A woken sleeper is pushed to
  the head of the ready queue, which keeps sleep latency at about one tick.
- Scheduling assumes exactly one CPU. Queue updates are protected by disabling
  interrupts, which is a complete lock for the timer but would not be enough
  once a second CPU runs the scheduler concurrently.
- Everything runs on the kernel's single privilege stack per thread: a thread
  preempted in ring 3 resumes on the same address space only because the
  scheduler switches CR3 before it returns, and the scheduler compares CR3
  itself rather than keeping its own copy of which space is loaded.
- There are nineteen syscalls (numbers 0-18). No signals, no `dup`, no `seek`,
  no `pipe2`, no file-position sharing across `fork`, and no environment beyond
  the fixed one the loader builds.
- `fork` duplicates descriptors by value: each side has its own slot, its own
  file offset and its own copy of a pipe's endpoint, and both refer to the same
  read-only file. `exec` leaves the table untouched, so an open file or pipe
  survives a replacement image; there is no `O_CLOEXEC`, `dup`, `dup2`, `fcntl`
  or `seek`.
- `read` on descriptor 0 is line-buffered: it blocks until Enter, then returns
  the line including its newline, or as much of it as fits in the caller's
  buffer (the remainder stays buffered for the next call). It never reports
  end-of-file. It echoes through the console, handles backspace and ignores
  other control characters; there is no raw mode, no arrow-key editing and no
  history.
- Syscalls run with interrupts disabled, so they are never preempted; the
  blocking calls (`waitpid`, pipe I/O, `sleep`, console read) explicitly enter
  the scheduler, which switches to a thread whose saved RFLAGS has interrupts
  enabled, and the blocked thread resumes inside the same syscall afterwards.
  A long computation inside a syscall still delays every other thread.
- A fault in ring 3 kills the process that caused it; its parent sees a
  non-zero status, but there are no signals, so the cause is not communicated.
  The kernel
  records the status in the process slot (`exited 0`, `killed by a fault`),
  prints the exception, CR2 and the thread name, and reaps the thread, address
  space, descriptors and process slot like a normal exit. A fault taken in
  *kernel* mode is still fatal for the machine, as are NMI, double fault and
  machine check wherever they arrive.
- `write` copies at most 4096 bytes per call through a per-process bounce
  buffer (a longer buffer is refused with `-EINVAL`, not truncated) and prints
  on COM1 and the framebuffer. Descriptors 1 and 2 are the same sink; a file
  descriptor is read-only, and writing to one returns `-EBADF` because the VFS
  has no write path. A pipe write is capped by its free space and may be
  partial.
- Pipes hold 1024 bytes. A write larger than the free space blocks until the
  reader drains some, but a single write can still be split; a reader that
  closes its end makes further writes fail with `-EPIPE`. There is no polling
  interface, no `select`, and no non-blocking mode.
- The shell supports quotes, backslash escapes, `$NAME` expansion, input
  redirection and up to four pipeline stages, but not output redirection (the
  filesystem cannot create files), globbing, command substitution, background
  jobs or job control. A line and a word are capped at 192 bytes, a stage at 8
  words. A bare name is looked up as `$PATH/<NAME>.ELF`; a name containing `/`
  is resolved against the working directory. The runtime's `printf` covers `%s %c %d %i %u %x %p %%`
  and refuses other conversions.
- The ELF loader supports static `ET_EXEC` x86_64 images only. `ET_DYN` (PIE),
  `ET_REL`, `PT_INTERP` (dynamic linking), shared libraries, TLS and
  relocation processing are all refused with `ELF_ERR_TYPE` or
  `ELF_ERR_UNSUPPORTED`; a program must be linked against `user/user.ld`
  (`-static -no-pie`). The load window is `[0x400000, 0x40000000)`.
- A process is one thread. `fork` clones the whole address space but there is
  no user-level thread creation, no thread-group object and no signal
  handling. A parent can wait for one named child or for any child; the child
  table is a fixed 32-slot mask, so a process cannot have more than 32
  simultaneous children.
- Time slicing is wall-clock only: the slice is 10 timer ticks (100 ms) and is
  not adjusted for threads that block early, and a thread that disables
  interrupts for a long time delays every other thread.
- The double-fault path cannot be tested without deliberately corrupting the
  kernel stack; the gate and IST stack are installed but unexercised.
- The APIC is used only as a virtual-wire bridge for the PIC. No APIC timer,
  no I/O APIC routing, no SMP bring-up yet.
- Framebuffer console supports 32 bpp RGB only; the console is 80x50 cells at
  1280x800, so status lines are kept under 80 columns.
- A panic halts the machine, including a fault raised by the kernel itself
  while it is running kernel code. Faults raised by ring 3 code do not panic;
  see the ring 3 limitation above.
- Release builds are not byte-for-byte reproducible (GCC output and ISO
  timestamps).

## Hardware tested

| Platform | Firmware | Result |
| --- | --- | --- |
| QEMU 8.2.2 `-M q35`, 512 MiB | SeaBIOS 1.16.3 (BIOS) | boots on own page tables with heap, ACPI, PCI, PS/2 and AHCI+FAT32 up; 101 timer ticks; exception, vector, input and storage tests |
| QEMU 8.2.2 `-M q35`, 512 MiB | OVMF edk2-stable202402 (UEFI) | boots on own page tables with heap, ACPI, PCI, PS/2 and AHCI+FAT32 up; 101 timer ticks |
| Physical x86_64 machines | — | not tested |

No physical hardware compatibility is claimed.

## Milestone 20 — user-space graphics architecture

Status: `TESTED (QEMU, BIOS)` for the ring 3 server, desktop and three
applications; the kernel side is tested for both firmwares by the boot
self-test. Detail and contracts live in
[GRAPHICS_ARCHITECTURE.md](GRAPHICS_ARCHITECTURE.md),
[GRAPHICS_SERVER.md](GRAPHICS_SERVER.md),
[WINDOW_MANAGER.md](WINDOW_MANAGER.md),
[GUI_TOOLKIT.md](GUI_TOOLKIT.md),
[INPUT_ARCHITECTURE.md](INPUT_ARCHITECTURE.md),
[DESKTOP_ARCHITECTURE.md](DESKTOP_ARCHITECTURE.md) and
[GRAPHICS_TESTING.md](GRAPHICS_TESTING.md).

| Component | Status | Evidence |
| --- | --- | --- |
| Shared-memory objects (create, attach, last detach frees, fork shares) | TESTED | `SELFTEST : graphics IPC (shared memory, messages, input) ok` at boot |
| Bounded message queues (300 sends, `EBUSY` when full, FIFO receive) | TESTED | the same self-test |
| One screen mapping for one process (`VMM_FOREIGN`), second refused | TESTED | the same self-test; the server maps the screen in ring 3 |
| Drained PS/2 input queue for `SYS_INPUTPOLL` | TESTED | the same self-test; the server draws the cursor from it |
| Input-driven server (`SYS_INPUTWAIT`: driver/message wake, tick timeout) | TESTED | `SLEEPTEST: input_wait with no input returned 0 after` on both firmwares; the server's `input waits:` line shows waits woken by input and by messages, with idle timeouts only when nothing happens; `test-gfx` 33/33 with the wake path in place |
| Kernel exit notification (`from == 0`, `ECHOS_GFX_MSG_EXIT`) | TESTED | `force quit 'System Monitor'`, `client pid 122 exited, 1 window(s) removed` |
| Ring 3 graphics server (compositor, z-order, focus, decorations) | TESTED | `ready, compositing in ring 3`; 7 screendump checks |
| Ring 3 desktop shell (panel, launcher, task buttons, fork/exec/reap) | TESTED | `user-space shell pid`; launcher open/close, three applications |
| Three applications (System Monitor, Files, Settings) | TESTED | `window 3 'System Monitor'`, `Files : window`, `Settings : window` and their body pixels |
| Input routing (keys to the focus, clicks to the window under the pointer, right click force quit) | TESTED | `key 30 -> window 3`, `force quit 'System Monitor' pid 122` |
| Invalid requests are refused and damage nothing | TESTED | unknown window ids and foreign commands in the server; the session keeps drawing |
| UEFI graphics session | **UNVERIFIED** | the UEFI boot test did not finish inside the 300 s command limit |
| Server restart recovery | **NOT IMPLEMENTED** | documented, not tested |

## Milestone 16 — filesystem integrity and storage reliability

Status: source complete and compiled warning-free. The live execution of the
storage suite and the reboot-persistence suite is **UNVERIFIED** here because
QEMU/xorriso/mtools are not installed in this environment. Nothing below is
claimed as a QEMU pass.

| Component | Status | Evidence |
| --- | --- | --- |
| Atomic `O_APPEND` (position from on-disk size, one lock covers lookup+write) | COMPILED | `kernel/fs/fat32.c` `fat32_append`; `kernel/fs/fd.c` calls `vfs_append` |
| VFS append operation with fallback | COMPILED | `vfs_ops.append`, `vfs_append()` in `kernel/fs/vfs.c` |
| Failure-safe truncation (publish entry, detach tail, then free) | COMPILED | `fat32_truncate` rewritten in `kernel/fs/fat32.c` |
| Mount geometry validation (device capacity, FAT capacity, root cluster, cluster size) | COMPILED | `fat32_mount` bounds checks |
| Bounded cluster-chain traversal (cycle guard) | COMPILED | `chain_count`, `chain_nth`, `dir_find` guards (pre-existing, re-audited) |
| AHCI LBA28/LBA48 selection and range rejection | COMPILED | `issue_command(..., bool lba48, ...)`, `ahci_read`/`ahci_write` |
| Block read NULL/zero-capacity validation | COMPILED | `block_read`, `block_range_ok` |
| Multiple-descriptor append regression test | COMPILED | `user/bin/appendtest.c` → `APPENDTEST.ELF` |
| Writable-storage disk image integration | COMPILED | `scripts/mk-testdisk.sh` installs STORAGETEST/PERSIST/APPENDTEST |
| Live storage suite (`make test-storage`) | UNVERIFIED | `scripts/test-storage.sh` (needs QEMU + mtools) |
| Reboot persistence (`make test-persist`) | UNVERIFIED | `scripts/test-persist.sh` (needs QEMU + xorriso + mtools) |

Known limitations kept honest: FAT32 has no journal, so arbitrary power loss can
leave leaked clusters (never a live file pointing at freed ones, given the new
truncation order); directory-entry creation is not transactional; there is no
open-unlink retention (a file removed while open is freed immediately); only one
filesystem is mounted; and the AHCI driver still issues one sector per polled
command with no NCQ or hotplug.

## Milestone 11 — memory and process infrastructure

Status: `TESTED (QEMU only)`. The BIOS and UEFI boot suites, the exception,
input and interactive-shell scripts, and the new `MMAPTEST.ELF`/`FPUTEST.ELF`
programs all pass on the current tree. No physical hardware has been used; the
virtual network device and full ACPI power management remain unimplemented and
are listed as blockers rather than claimed.

| Component | Status | Evidence |
| --- | --- | --- |
| Frame reference counts, shared frames, double-free panic | TESTED | boot demo shares a frame 1→2→1→0, `PMM audit` reports 0 double frees |
| Allocation failure, rollback and audit | TESTED | `pmm_audit()` at every boot; refusal paths leave the free count unchanged |
| Copy-on-write `fork` | TESTED | kernel COW demo plus `MMAPTEST` fork/child store; parent page stays `0x5A` |
| Demand paging of anonymous regions | TESTED | `MMAPTEST` maps 8 pages lazily (0 leaf frames) and faults them in to exactly 8 frames |
| `mmap`/`munmap`/`mprotect` from ring 3, VMA metadata | TESTED | `MMAPTEST` checks alignment, length overflow, overlap, VMA limit, partial unmap, and two contained faults |
| Kernel access to COW/lazy user buffers | TESTED | interactive shell test: forked child `read(2)`s into a static buffer without a ring 0 fault |
| Heap diagnostics and stress | TESTED | random 48-block alloc/free/realloc/verify demo; live, peak, largest free, allocation and failure counts |
| Mutex, spinlock, semaphore, condition variable, wait queues | TESTED | boot demo: 500/500 increments under each lock, semaphore handshake, condvar wakeup, no leaked stacks |
| Per-thread FPU/SSE state (FXSAVE/FXRSTOR) | TESTED | `FPUTEST`: live XMM across switches, MXCSR isolated between four processes, restore verified against the saved image |
| Priority scheduling and statistics | TESTED | boot demo: priority 29 runs before 2; equal priorities stay round-robin |
| Process groups, sessions, per-process priority | TESTED | `getpgrp`/`setpgid`/`getprio`/`setprio`; fork inherits group, session and priority |
| Syscalls 19–32 and user wrappers | TESTED | `mmaptest`, `fputest`, shell and existing suites exercise every new call, including invalid-input refusals |
| Malformed-user-program containment | TESTED | `BADCALL`: 25 malformed calls (null/wild pointers, wrapped lengths, bad descriptors, misaligned mappings) are refused with their documented errno; the process continues, maps and unmaps a page, and exits 0 |
| Shell grammar: quotes, `$NAME`, history, pipelines, `<` redirect | TESTED | interactive QEMU session: quoted arguments, `$ECHOS` expansion, `cat < /HELLO.TXT`, `echo "one two" | cat`, `history`, plus the existing built-ins and external exec |
| `dup2` and descriptor plumbing | TESTED | pipelines run through real pipes and `dup2`; the boot suite still reports zero leaked descriptors and pipes after every process |
| Signal generation, pending set, masks, `sigpending`, `sigsuspend` | IMPLEMENTED, UNVERIFIED | `kernel/proc/signal.c`; `SIGTEST`/`SIGMASKTEST`/`SIGNALSTRESS` written but not run (no QEMU) |
| Validated handler frames and `SIGRETURN` | IMPLEMENTED, UNVERIFIED | frame layout and `rip`/`rsp`/`rflags` validation in `documentation/PROCESS_CONTROL.md`; `SIGTEST` checks register and local survival |
| Default actions: terminate, stop, continue, ignore | IMPLEMENTED, UNVERIFIED | `signal_deliver_pending`; `SIGCHILDTEST`/`JOBTEST` exercise stop, continue and kill statuses |
| Interrupted system calls (`EINTR`, no auto-restart) | IMPLEMENTED, UNVERIFIED | tty, pipe, `wait` and `sleep` paths; `PIPEJOBTEST` stops a pipeline mid-read and requires a byte-exact count |
| Process groups and sessions (`getpgrp`, `setpgid`, `setsid`, `getsid`) | IMPLEMENTED, UNVERIFIED | `PGROUPTEST`/`SESSIONTEST`, including the cross-session `EPERM` rule |
| Terminal line discipline, termios, foreground group | IMPLEMENTED, UNVERIFIED | `kernel/drivers/tty.c`, `TTYTEST`; canonical editing, `^C`/`^Z`/`^D`, `SIGTTIN` for background readers |
| Shell job control (`&`, `jobs`, `fg`, `bg`, `wait`, one group per pipeline) | IMPLEMENTED, UNVERIFIED | `user/bin/shell.c`; `scripts/test-jobs.sh` drives a real session through the monitor |
| Wait options and status encoding | IMPLEMENTED, UNVERIFIED | `ECHOS_WNOHANG`/`WUNTRACED`/`WCONTINUED`; `SIGCHILDTEST` requires one report per transition |

Limitations introduced or still present:

- `mmap` supports anonymous private mappings only. File-backed and `MAP_SHARED`
  mappings are refused with `ENOTSUP` because there is no page cache and x86
  cannot deny a user process read access to a mapped page; `MAP_FIXED` and
  `PROT_NONE` are refused for the same reason.
- A forked child starts with the documented default FPU state, not the
  parent's live registers; isolation is guaranteed, inheritance is not
  (POSIX does not require it either).
- AVX/XSAVE and the extended processor state are deliberately unsupported.
  Only CPUs with FXSR+SSE+SSE2 get floating point; anything else is detected
  and left disabled rather than enabled blindly.
- `pmm_frame_refcount` is one byte per frame in `.bss`, which is simple and
  auditable but does not scale to very large RAM; a counted-frame bitmap would
  be the next step.
- There is still one CPU: priorities are a linear scan of the ready queue with
  round-robin among equals, and no affinity or per-CPU structures exist.
- Signals are a documented subset, not POSIX: no `SA_*` flags, no `siginfo_t`,
  no queued or realtime signals, no core dumps. `SIGPIPE` is not generated on
  `EPIPE`. XMM/x87 state is not preserved across a handler. `TOSTOP` and
  terminal window sizes are not implemented. See
  `documentation/PROCESS_CONTROL.md` §12.
- USB, NVMe, SMP and ACPI power management are **not implemented**, and there
  is no socket API, so no application can open a connection yet;
  `CLOCK_REALTIME` is refused because no wall clock exists.
- Networking is **verified on the wire** under QEMU with a real emulated
  VirtIO-net device: DHCP obtains a lease, the gateway ARP resolves, ICMP echo
  replies arrive, a UDP datagram is echoed by a host service, DNS returns a
  real A record, and a TCP client completes HANDSHAKE -> data -> TIME-WAIT.
  `net_runtime_test()` prints one `NETTEST` line per stage and
  `scripts/test-network.sh` asserts it. What remains partial: no TCP listener,
  no socket API for arbitrary programs, no IPv6, no modern (0x1041) VirtIO
  device support, and the UEFI path with a NIC has not been re-tested inside
  this environment's command time limit.
- Writable FAT32, GPT parsing, user accounts and the graphics primitives are
  implemented; storage persistence is covered by `scripts/test-persist.sh`.
  GPT parsing has a synthetic self-test, and the graphics primitives are
  checked against an off-screen buffer at boot.
