# EchOS

EchOS is an independent, general-purpose operating system for x86_64 written
from scratch in freestanding C17 and x86_64 assembly. It boots directly on
bare metal through the [Limine](https://github.com/limine-bootloader/limine)
bootloader under both legacy BIOS and UEFI, from the same kernel image.

[Download echOS Live](https://raw.githubusercontent.com/echoplexedits-coder/echOS/main/downloads/echOS-Live.iso) · [Boot instructions](downloads/README.md)

[VMware Workstation package](downloads/README.md#vmware-workstation-pro) · [Network setup](NETWORKING_GUIDE.md)

Press **Ctrl+Space**, type **Browser** and press **Enter**. Open the
offline guide, visit a simple HTTP or HTTPS site, or press **Ctrl+F**
to find text. The VMware bundle is configured for Intel E1000 Ethernet and NAT.
Desktop apps can sleep until input arrives, and the menu bar shows UTC.
See the [desktop guide](DESKTOP_USER_GUIDE.md#browser) for network setup and the [web milestone](documentation/WEB.md) for TLS limits and tests.

The optional [native Firefox runtime](documentation/FIREFOX.md) runs the
Firefox ESR version command inside echOS. Build a private image with
`make firefox-iso` or `make firefox-vmware`, then run `firefox --version`
in Terminal. The graphical Firefox window is still in development.

![Browser start page on echOS Live](documentation/screenshots/gfx-browser.png)

---

## Project milestones

| Milestone | State |
| --- | --- |
| 1. Development environment, source tree, build system | implemented and in use |
| 2. Bootable kernel through Limine, hybrid BIOS/UEFI ISO | implemented, boot-tested in QEMU (BIOS + UEFI) |
| 3. Own GDT/TSS, IDT with exception handlers, PIC/APIC, PIT timer | implemented, boot-tested in QEMU (BIOS + UEFI) |
| 4. Physical frame allocator, VMM, own page tables | implemented, boot-tested in QEMU (BIOS + UEFI) |
| 5. Kernel heap, ACPI/PCI discovery, PS/2 keyboard and mouse | implemented, boot-tested in QEMU (BIOS + UEFI); input tested with injected QEMU events |
| 6. AHCI block devices, FAT32, VFS (read-only) | implemented, boot-tested in QEMU (BIOS + UEFI) against a 64 MiB FAT32 disk |
| 7. Preemptive scheduler, kernel threads, context switching, sleep, reaping | implemented, boot-tested in QEMU (BIOS + UEFI); threads that never yield still interleave on the 100 ms slice, a sleeper wakes on time, dead stacks are freed |
| 7. Ring 3 user mode, per-process address space, `int 0x80` syscalls | implemented, boot-tested in QEMU (BIOS + UEFI); replaced in Milestone 8 by real executables |
| 8. ELF64 loader, native user programs, per-process file descriptors | implemented, boot-tested in QEMU (BIOS + UEFI); six static ELF64 images are loaded from `/BIN` on the FAT32 volume, run in ring 3, served seven syscalls and reclaimed; ten load/run/exit cycles plus five faulting and fifteen refused loads leave every counter back at its baseline |
| 9. Process lifecycle, real `fork`/`exec`/`wait`, scheduler blocking, pipes, console input, directory iteration, user-space shell | implemented, boot-tested in QEMU (BIOS + UEFI); sixteen native programs, nineteen syscalls (0-18), a parent/child table with zombies and reparenting, blocking pipe and console IPC, and an interactive shell driven by QEMU monitor keystrokes; 89 processes and 3 churn rounds leave every counter back at its baseline |
| 10 | multiprocessor scheduling and USB are still not started |
| 11. Memory and process infrastructure: refcounted frames with double-free detection, copy-on-write `fork`, demand-paged anonymous mappings, `mmap`/`munmap`/`mprotect`, VMA manager, heap diagnostics and stress test, mutex/spinlock/semaphore/condvar/wait queues, per-thread FXSAVE state, priority scheduling, process groups and sessions, syscalls 19–32 | implemented, boot-tested in QEMU (BIOS + UEFI); two new ring 3 programs exercise lazy pages, COW across fork, `mprotect`, contained faults, and MXCSR isolation between four processes; every allocator, address-space and FPU counter returns to baseline |
| 12. Networking with VirtIO or Intel E1000, DHCP, ARP, ICMP, UDP, DNS and TCP | QEMU network tests and an isolated HTTPS fixture exercise the stack. One outbound browser stream is supported. |
| 13. Shell and ABI: quote-aware parsing, `$NAME` expansion, command history, four-stage pipelines, input redirection, `dup2` (syscall 33) | implemented, interactive shell test in QEMU (BIOS) passes; output redirection is refused because the filesystem is still read-only |
| 14. Shell, pipeline and descriptor integrity audit: parser edge cases, pipeline ownership and cleanup, `dup2` accounting, and a scheduler ready-queue fix | implemented, boot-tested in QEMU (BIOS + UEFI) and driven interactively (40 checks); found and fixed a ready-queue corruption that deadlocked any three-stage pipeline |
| 15 / 16. Writable storage (AHCI write path, FAT32 mutation, shell `>`/`>>`) and storage reliability (atomic append, failure-safe truncation, mount validation, LBA28/48) | implemented; the storage suites were not re-run in the session that added Milestone 19 |
| 18. Signals, TTY, process groups, sessions and shell job control | implemented; its suites were not re-run in the session that added Milestone 19 |
| 19. Graphics engine, window manager and desktop shell: surfaces, rasterisers, alpha blending, bitmap text, a software compositor (z-order, focus, decorations, damage, partial present), a panel with launcher and live counters, three applications and a save-under cursor | implemented and **tested in QEMU (BIOS)**: 72 pixel-exact boot checks on both firmwares, plus `make test-desktop`, which injects real mouse/keyboard input and compares real 1280x800 screendumps |
| 20. [User-space desktop](#the-user-space-desktop) with a floating Dock, searchable launcher, menu bar, Control Centre and eight native apps. The compositor and clients run in ring 3 using shared surfaces and message queues. | Tested in QEMU on BIOS and UEFI. See the [graphics checks](documentation/GRAPHICS_TESTING.md). |
| 21. Project AURORA rendering performance: multi-rectangle damage tracking (disjoint regions painted independently instead of their bounding box), row-based text/blit/alpha primitives with single clip computation, graphics diagnostics (worst-frame pixels, region count) | implemented in ring 3 only; **tested in QEMU (BIOS)** with `make test-gfx`: the original 33 checks passed alongside `make test-desktop`. No visual regression. Benchmark report in documentation/performance/ |

The full, continuously updated dashboard is in
[documentation/STATUS.md](documentation/STATUS.md); design notes live in
[documentation/ARCHITECTURE.md](documentation/ARCHITECTURE.md) and the
running record of decisions in
[documentation/DEVELOPMENT_LOG.md](documentation/DEVELOPMENT_LOG.md).

What the kernel currently does:

- validates the Limine base revision and refuses to run on an unsupported one
- takes the framebuffer, memory map, HHDM, firmware type, bootloader identity,
  command line and executable load addresses from Limine
- installs its own GDT (kernel code/data, user code/data) and a 64-bit TSS with
  an RSP0 stack and a dedicated double-fault IST stack
- builds a 256-entry IDT: CPU exceptions 0-31, remapped hardware IRQs 32-47,
  and a stub for every remaining vector, so an unexpected vector 48-254 is
  named and panics instead of being mistaken for a spurious interrupt
- builds a physical frame allocator from the Limine memory map: a 4 KiB frame
  bitmap that starts fully reserved and releases only usable RAM, keeping low
  memory, the kernel image and every Limine structure still in use (responses,
  pointer arrays, bootloader strings, command line) out of circulation
- builds its own 4-level page tables and switches CR3 to them: kernel text
  read-execute, rodata read-only, data/bss writable and non-executable (NX),
  and a direct map of every RAM region at the HHDM offset
- maps device apertures (the local APIC, the framebuffer) into a dedicated
  uncached window instead of editing the bootloader's page tables
- proves the mapping at boot: allocates a frame, maps it, writes and reads a
  pattern through it, unmaps it and returns the frame to the allocator
- brings up a page-backed kernel heap in its own 512 MiB virtual range:
  boundary-tagged blocks, first-fit allocation, immediate coalescing on free,
  `kmalloc`/`kcalloc`/`krealloc`/`kfree`
- proves the heap at boot: allocations are written, freed out of order, the
  coalesced space is reused, the surviving block is verified byte by byte and
  the heap must end with zero bytes in use
- discovers ACPI tables from Limine's RSDP: checksum-validated RSDT/XSDT,
  table list, and MADT parsing for CPUs, enabled CPUs and the I/O APIC
- enumerates the PCI bus through configuration mechanism #1, probing all 256
  buses and functions of multi-function devices, and records what it finds
- drives the PS/2 controller, keyboard and mouse: controller self-test and
  configuration, keyboard scancode-set translation with modifier and US-layout
  decoding, 3- or 4-byte mouse packets with wheel support, and separate
  keyboard/mouse event queues filled from IRQ1 and IRQ12
- finds the AHCI controller on the PCI bus, brings up its SATA ports, issues
  IDENTIFY and READ DMA EXT commands, and registers each drive as a block
  device
- parses a FAT32 volume (BPB, FAT chains, 8.3 directory entries), mounts it
  read-only at `/` through a small VFS, and reads and verifies a file from the
  attached test disk at every boot
- enables the local APIC in virtual-wire mode so 8259 PIC interrupts actually
  reach the CPU, remaps the PIC to 0x20-0x2F and unmasks IRQ0
- programs PIT channel 0 at 100 Hz, enables interrupts and measures real
  IRQ0 timer ticks while idling in `hlt`
- runs kernel threads on a preemptive round-robin scheduler: the running
  context becomes the idle thread, each thread gets its own 8 KiB kmalloc'd
  stack and a saved context (callee-saved registers, RSP, RIP, RFLAGS), and
  IRQ0 preempts the running thread when its 10-tick (100 ms) slice is used up
- switches only after sending the EOI, so the controller can raise the next
  tick while the preempted thread is not scheduled
- blocks threads for a number of milliseconds on the timer, wakes them at the
  head of the ready queue, and frees the stacks of finished threads
- gives each process its own address space: a fresh PML4 whose lower half is
  empty and whose kernel entries 256-511 are copied from the kernel space, so
  every process sees the same kernel and none of its neighbours
- loads a static ELF64 executable from a VFS path such as `/BIN/HELLO.ELF`:
  the whole file is validated first (ident, class, endianness, version,
  machine, type, header and program-header sizes and bounds, every PT_LOAD's
  offset, file size, memory size, alignment, permissions and address range,
  entry point, and 64-bit overflow at each step), then the segments are mapped
  page by page into the new space with `PF_R`/`PF_W`/`PF_X` honoured, NX set on
  every data page, BSS zeroed, pages shared by two segments given the union of
  their permissions, and any page that would be both writable and executable
  refused; a failed load destroys the partial space and its frames
- builds the initial user stack (`argc`, `argv`, `envp`, `auxv`, strings shown
  below), enters at `e_entry` with that stack pointer, and drops to ring 3 with
  `iretq` through the GDT user selectors
- reads files by path through the VFS, including FAT32 long file names
  (checksum-validated `0x0F` entry chains), so `/BIN/FAULTTEST.ELF` is found
  under the short name `FAULTT~1.ELF`
- loads TSS.RSP0 with the scheduled thread's own kernel stack on every switch,
  so an interrupt taken in ring 3 lands on that thread's stack and not on a
  stale one
- enters the kernel through `int 0x80` (a DPL-3 IDT gate) and serves nineteen
  syscalls (0-18) - `exit`, `write`, `getticks`, `getpid`, `open`, `read`, `close`,
  `fork`, `exec`, `waitpid`, `pipe`, `sleep`, `yield`, `getppid`, `opendir`,
  `readdir`, `meminfo`, `clear` - checking the syscall number, the argument
  ranges, every user pointer and length against the caller's page tables, and
  that the space the caller describes is the one loaded in CR3, before copying
  any byte (up to `SYS_IO_MAX` 4096 bytes through a per-process bounce buffer)
- keeps a process table of 32 slots with unique PIDs, a parent slot index, a
  children bitmask and the states `CREATED`, `READY`, `RUNNING`, `BLOCKED`,
  `ZOMBIE` and `REAPED`; illegal transitions panic, only `process_release`
  destroys a space, and a child that exits becomes a zombie its parent collects
  with `waitpid`, while an orphan is adopted and released deterministically
- implements `fork` by cloning the caller's user pages eagerly into a new
  address space, copying the descriptor table per the documented shared-file
  policy and resuming the child in the parent's user frame with `rax = 0`; every
  allocation failure rolls the partial child back and leaves the parent running
- implements `exec` transactionally: the replacement ELF is validated and
  mapped into a separate space first, then committed, then the old space is
  released - a failed exec leaves the calling image untouched and returns errno
- blocks and wakes threads on per-object wait channels (`scheduler_block`,
  `scheduler_wake_all`) for `waitpid`, `pipe` readers and writers, console
  readers and `sleep`; a blocked thread is never runnable, and no wait path
  busy-spins
- implements 1024-byte pipes with a read and a write end, EOF when the last
  writer closes, `-EPIPE` when the last reader is gone, blocking on empty and
  full, and partial reads - with the buffer freed when the last descriptor to it
  is closed
- turns PS/2 scancodes into a line-buffered console path: IRQ1 only enqueues
  raw characters, `console_input_poll()` assembles and echoes lines in thread
  context, and a blocked reader is woken by a completed line
- iterates directories through `opendir`/`readdir` over the existing VFS and
  FAT32 long-file-name entries, reporting name, type and size with
  end-of-directory and type errors
- answers `getinfo` with PID, PPID, state, exit status and name from the process
  table only - no kernel or physical addresses - for the shell's `ps`
- gives every process a 16-entry descriptor table with `stdin`/`stdout`/
  `stderr` pre-opened, backed by VFS nodes, with `-EBADF`/`-ENOENT`/`-ENOTSUP`/
  `-EISDIR`/`-ENOTSUP` reported honestly instead of a fake success
- tears a process down when its thread exits or faults: the space is destroyed
  from `process_release` on the reaping path (never while CR3 still names it,
  never while its stack is in use), its user frames go back to the frame
  allocator and its descriptors are closed
- contains faults raised by ring 3 code: the process that caused one is killed
  and reclaimed like a normal exit, while the kernel and the other processes
  keep running
- decodes page faults (CR2, present/write/user bits) and panics with register
  state for any exception the kernel cannot attribute to a user process
- initialises a 16550 UART on COM1 and a linear-framebuffer text console
- renders an 8x8 bitmap font at 2x scale with per-pixel colour modes taken
  from the framebuffer description
- prints a boot banner, a boot report and subsystem status lines

What does **not** exist yet (and is therefore not claimed): SMP or multiple
CPUs, USB, NVMe, audio, power management, a POSIX libc, dynamic linking or
shared libraries, a package manager, a TCP listener or a general socket API,
window resizing handles or snapping, a ring 3 window protocol (a user program
cannot open a window yet), GPU acceleration or vsync, and any physical
hardware validation. Each of those is a named future milestone, not a hidden
stub, and the full list with its evidence is in
[KNOWN_LIMITATIONS.md](KNOWN_LIMITATIONS.md) and
[documentation/STATUS.md](documentation/STATUS.md).

---

## Desktop (Milestone 19)

`make test-desktop` boots entry 6 (`echos.desktop=1`), where the kernel hands
the framebuffer to the desktop compositor instead of ending on the text
console. The desktop draws its frames itself into a 1280x800 back buffer:

- a wallpaper gradient, a 32-pixel panel with a start button, one button per
  application, a network indicator and the PIT uptime, a launcher, three
  applications and a save-under mouse cursor;
- a window manager with z-order, focus, a title bar, close and maximise
  buttons, an alpha shadow, damage tracking and partial presentation;
- applications that render live kernel state: uptime and ticks, heap use,
  process and thread counts, free frames and syscall counts, the real FAT32
  root directory through the VFS, and a version/screen summary.

![EchOS desktop in QEMU](documentation/screenshots/qemu-desktop.png)

![The launcher open over the windows](documentation/screenshots/qemu-desktop-launcher.png)

Both pictures are converted from real QEMU `screendump` output that
`scripts/test-desktop.sh` also compares pixel by pixel (panel, wallpaper,
window z-order, launcher, cursor). The design, the contracts and every
limitation are in
[documentation/GRAPHICS_DESKTOP.md](documentation/GRAPHICS_DESKTOP.md).

### The user-space desktop

Choose **EchOS v0.1 (graphics session)** in Limine to run the ring 3
desktop. See the [desktop guide](DESKTOP_USER_GUIDE.md) for setup, file
operations and keyboard shortcuts. The following screenshots come from
QEMU running `make test-gfx`.

![Pacific wallpaper and floating Dock](documentation/screenshots/gfx-boot.png)

Press **Ctrl+Space** to search the eight installed apps. Click a running
app in the Dock to bring its window back. **Alt+M** minimises the active
window and **Alt+W** requests that it close.

![Launcher with app descriptions](documentation/screenshots/gfx-launcher.png)

Files offers list and grid views, sortable names and sizes, and a details
pane. **Alt+Left** and **Alt+Right** retrace your folder history.
Press **Space** for Quick Look and use the arrows to preview adjacent files.

![Files with the root directory and details](documentation/screenshots/gfx-files.png)

![Files previewing a filtered text file](documentation/screenshots/gfx-preview.png)

![Quick Look in Files](documentation/screenshots/gfx-quicklook.png)

Light mode is the default. Use Settings or Control Centre to change the
appearance and accent for new windows.

![Settings in light mode](documentation/screenshots/gfx-settings-light.png)

![Settings in dark mode](documentation/screenshots/gfx-settings.png)

![The Terminal listing files on the test disk](documentation/screenshots/gfx-terminal.png)

![The Calculator with its keypad](documentation/screenshots/gfx-calculator.png)

![The Text Editor with /HELLO.TXT open](documentation/screenshots/gfx-editor.png)

![The System Monitor with stat cards, a sparkline and the process table](documentation/screenshots/gfx-app.png)

The tokens, the wallpaper formula, the components and the preferences file
are documented in
[documentation/DESIGN_SYSTEM.md](documentation/DESIGN_SYSTEM.md).

---

## Native applications

Native programs are compiled from ordinary freestanding C in `user/` and loaded
from `/BIN` at boot. They are real ELF64 executables - `readelf -h` on them
says `Type: EXEC`, `Machine: Advanced Micro Devices X86-64`, no `INTERP`
segment - and the kernel neither contains nor prints their text.

| Program | What it proves |
| --- | --- |
| `BROWSER.ELF` and `FETCH.ELF` | Native HTML rendering and worker-based HTTPS downloads with certificate verification. See [browser tests](documentation/WEB.md#verification). |
| `SHELL.ELF` | built-ins over real VFS/process/memory syscalls, PATH lookup, `fork` + `exec` + `waitpid` for external commands, and interactive line input |
| `HELLO.ELF` | the loader, the initial stack, `SYS_WRITE` and `SYS_EXIT` |
| `FILETEST.ELF` | `open`/`read`/`close` over the VFS, EOF, and four documented error codes |
| `ARGVTEST.ELF` | `argc`, `argv`, `envp` and `auxv` arrive intact and point into the stack page |
| `FAULTTEST.ELF` | a ring 3 page fault kills only that process, and its descriptor, space and frames are released |
| `PROCESS.ELF` | `SYS_GETPID`, `SYS_GETTICKS`, real computation, a `-ENOSYS` refusal and a nonzero exit status |
| `SPINNER.ELF` | two copies share virtual addresses but not frames, and are preempted in ring 3 |
| `FORKTEST.ELF` | `fork` returns 0 in the child and the PID in the parent, writable pages are private, and four children are collected in order with their own statuses |
| `EXECTEST.ELF` | exec keeps PID and PPID, replaces the image, and every failure (missing path, directory, non-ELF, relative path) is transactional |
| `WAITTEST.ELF` | a blocking `waitpid`, a zombie collected immediately, `ECHILD` for a stale PID, and multi-child order |
| `PIPETEST.ELF` | ordering, partial reads, EOF, `EPIPE`, and 2000 bytes through a 1024-byte pipe with both ends blocking |
| `SLEEPTEST.ELF` | zero, tick and millisecond sleeps, rounding, `yield` and wake ordering |
| `PROCESSTEST.ELF` | `getinfo` sees only this table, shows a blocked parent while the child runs, and `meminfo` is consistent |
| `DIRTEST.ELF` | root, `/BIN`, empty and nested directories, long names, sizes and every error path |
| `INPUTTEST.ELF` | two line-buffered reads from the console, blocking until Enter arrives |
| `ORPHANTEST.ELF` | a child outlives its parent and is reaped by the orphan policy with its status intact |
| `GFXSERVER.ELF` | the ring 3 graphics server: the whole window system, composition, focus and input routing |
| `DESKTOP.ELF` | the ring 3 desktop shell: forks the server, its own panel, launcher and task buttons, forks and reaps applications |
| `MONITOR.ELF` | a GUI application drawing its own shared surface (kernel counters and the process list) and receiving keys |
| `FILES.ELF` | a GUI application over the real VFS, with scrolling and a list it reads from disk |
| `SETTINGS.ELF` | a GUI application that persists `/SETTINGS.CFG` with a real write |

The user ABI lives in `include/echos/abi.h` and is shared by kernel and user
code; the runtime in `user/runtime/` is a thin layer over `int 0x80`
(`user/include/echos/unistd.h`, `runtime.h`), not a libc. The initial stack is
`[argc][argv...][NULL][envp...][NULL][auxv pairs][AT_NULL]` with a 16-byte
aligned `rsp` at the top of the mapped stack page; `_start` passes `argc`,
`argv` and `envp` to `main` in `rdi`, `rsi`, `rdx`. The full contract - ELF
checks, page permissions, stack layout, syscall table, descriptor semantics and
the process lifecycle - is documented in
[documentation/ARCHITECTURE.md](documentation/ARCHITECTURE.md).

---

## Requirements

Build:

- `make`, `curl`, `tar`, `sha256sum`
- a C compiler that targets x86_64 ELF. Either an `x86_64-elf-gcc`
  cross-compiler, or a host `gcc` capable of `-ffreestanding -mcmodel=kernel`
  (the kernel never links against the host libc, so a host gcc is a
  supported, tested fallback — `make toolchain` prints which one is used)
- `xorriso` to package the ISO
- `qemu-system-x86_64` to run and test, plus OVMF firmware for the UEFI path

Install the last three either with your package manager
(`qemu-system-x86 xorriso mtools ovmf`) or rootlessly:

```sh
scripts/bootstrap-toolchain.sh            # sets up ~/.echos-tools
ECHOS_TOOLS=~/.echos-tools make iso
```

The rootless path downloads Ubuntu 24.04 packages into a private prefix and
extracts them with `dpkg-deb`; nothing is installed system-wide.

Verified tool versions for this milestone:

| Component | Version |
| --- | --- |
| Limine | 12.11.2 (pinned, SHA-256 verified on download) |
| Limine protocol base revision | 6 |
| GCC | 13.3.0 (`gcc -ffreestanding`, x86_64) |
| QEMU | 8.2.2 |
| xorriso | 1.5.6 |
| OVMF | edk2-stable202402 (Ubuntu `ovmf 2024.02`) |

---

## Build and run

```sh
make toolchain     # report compiler, xorriso, qemu, prefix
make tools         # download checksum-verified Limine 12.11.2 and build its host tool
make kernel        # compile + link build/echos.elf
make user          # build the forty-nine native user programs into build/user/bin
make iso           # build/echos.iso  (hybrid BIOS/UEFI, El Torito verified)
make testdisk      # build the 64 MiB FAT32 test disk used by the tests
make run           # boot the ISO in QEMU on BIOS (needs a display)
make run-uefi      # boot the ISO in QEMU on UEFI (OVMF), graphical
make test          # headless BIOS + UEFI boot tests, memory/heap/ACPI/PCI/timer
                   # checks, exception and unexpected-vector self-tests, injected
                   # PS/2 keyboard/mouse events, and an interactive shell session
                   # typed through the QEMU monitor
make test-exceptions  # only the deliberate page-fault self-test
make test-input    # only the injected PS/2 keyboard and mouse trace
make test-shell    # only the interactive user-space shell session
make test-desktop  # boot the desktop, inject mouse/keyboard, check screendumps
make test-surface  # check rounded rectangles and wallpaper sampling on the host
make test-gfx      # boot the user-space graphics session, inject mouse/keyboard, check screendumps
make clean
```

The user programs are ordinary freestanding C compiled into static ELF64
images by `scripts/build-user.sh` (host `gcc`/`ld`, `user/user.ld`, no libc, no
interpreter), and `scripts/mk-testdisk.sh` copies them to `/BIN` on the FAT32
test disk with mtools, together with the malformed fixtures the rejection
tests need. Nothing about their output is compiled into the kernel.

`make iso-bios` and `make iso-uefi` build the ISO and run only that firmware
path's boot test.

Environment overrides: `ECHOS_TOOLS=<prefix>`, `ECHOS_SERIAL`,
`ECHOS_DISPLAY`, `ECHOS_MEMORY`, `ECHOS_BOOT_TIMEOUT`.

The ISO is a single image that boots on both firmwares:

- `/boot/limine.conf` — Limine configuration (3 s menu timeout; one normal
  entry plus four entries only the test scripts select: exception,
  unexpected-vector, PS/2 input trace and the interactive shell)
- `/boot/echos.elf` — the same kernel for BIOS and UEFI
- `/boot/limine/limine-bios.sys`, `limine-bios-cd.bin`, `limine-uefi-cd.bin`
- `/EFI/BOOT/BOOTX64.EFI`

---

## Verification

`make test` boots the ISO twice in QEMU with the framebuffer disabled,
captures the kernel's serial output to `build/serial-bios.log` and
`build/serial-uefi.log`, and requires every line of
`tests/expected/bios.txt` / `tests/expected/uefi.txt` to appear verbatim. A
kernel panic on the serial line fails the test.

It then asserts on the timer for real: the reported PIT frequency, the tick
count at the end of the run and the number of ticks observed by the kernel's
`hlt` wait loop are all parsed out of the log and required to be at least
100. A programmed PIT that never delivers IRQ0 fails the test.

It then checks the scheduler, which is where a "cooperative" implementation
would diverge from this one: the log must show `Thread 1 : iteration 0`
*before* `Thread 0 : done`, and `Thread 0 : iteration 1` before
`Thread 1 : done`. The two spinner threads never call `thread_yield()`, so
that order is only reachable if IRQ0 really preempts them. The sleeper has to
report having blocked for 3-8 ticks for a 40 ms request at 100 Hz (a no-op
sleep would say 0, a sleep rounded up to a whole slice would say 10), and the
scheduler must report `3 created, 3 reaped, 0 ready` followed by
`thread stacks reclaimed, heap back to`. That last line is only printed when
`heap_used_bytes()` has returned to the value captured before the first thread
was created — a single leaked 8 KiB stack would panic the boot instead.

The user-mode phase is a test of the ELF loader, the syscall table and the
native programs rather than of a built-in blob. The order checks require the
loader's own summary (`32 invalid images rejected, 3 valid images loaded`)
*before* the first application line, `HELLO: hello from a native EchOS ELF64
program` after `Process 1 : /BIN/HELLO.ELF`, FILETEST's 27-byte read before
PROCESS.ELF starts, and PROCESS.ELF's deliberately unknown syscall 999 returning
`-ENOSYS` before it exits with status 7 — an exit status the kernel reads back
from the process, not one it chose. Exactly 55 processes must print
`exited with code 0` out of 83 that reached `SYS_EXIT`; the other 6 of the 89
processes created were killed by their own deliberate fault, and the remaining
28 exits deliberately used non-zero codes (forked test children, the refused
exec's 127 and the shell propagating it). Every exit status is compared with
what the parent collected, so a lost or invented status fails the test.
Exactly six ring 3 page faults must be contained one process at a time, and the
27 refusals the kernel prints must carry their documented error codes (`-9`
read after close, `-2` missing path, `-95` write-open on a read-only volume,
`-38` unknown syscall, `-32` pipe write with no reader, `2`/`3`/`4` exec
failures). The syscall counter must report exactly 40 refused calls, 83 exits,
13 opens and 89 processes, and `exits + killed-by-fault == processes created`
is asserted by the kernel itself. A program whose self-check fails exits with
code 1, which fails the boot test.

The lifecycle applications are ordered, not just present: FORKTEST's parent
must see its child's PID and unchanged page *before* the child reports its
private copy changed to 999, EXECTEST's three transactional failures must be
logged before its successful `exec` keeps pid and ppid, WAITTEST's blocking wait
must collect its child's status 33 before the zombie and `ECHILD` cases, and
PIPETEST's 2000-byte transfer can only finish if the writer blocks on a full
1024-byte buffer while the reader drains it. PROCESSTEST asserts from inside the
child that the process table shows both the running child and its *blocked*
parent, and DIRTEST requires the real root, `/BIN`, an empty directory and a
nested directory with a 27-byte long-named file.

After those programs the same `SHELL.ELF` binary is run with `-c` for every
built-in — `help`, `echo`, `pwd`, `ls /`, `ls /LEVEL1/LEVEL2`, `cat
/HELLO.TXT`, `ps`, `mem`, `uptime`, `cd /BIN`, `hello`, `ls` and a missing
command. The order checks require the help text before the echoed word, the
failed exec's `cannot execute (2)` before the churn phase, and the shell
propagating status 127 for the unknown command.

Each spinner must also report having spent at least 10 ticks — one full slice —
in ring 3, which is only possible if IRQ0 preempted it with CPL 3 and the
scheduler resumed it in the same address space. The two spinners are two copies
of the same executable, so the same virtual addresses must translate to
different frames; the kernel asserts that pairwise and panics otherwise, and the
`Isolation : 2 spaces, 0x...184 -> frames 0x... / 0x...` line in the log is that
check passing.

The mandatory stress phase closes the loop. Before it, the Milestone 8 leak
test still loads HELLO.ELF ten times, faults FAULTTEST.ELF five times and
refuses fifteen bad creations, each reaped fully before the next. Then three
churn rounds run FORKTEST, ORPHANTEST and PIPETEST again (27 processes in
total, every fork child collected and every pipe endpoint closed), and the
kernel compares
`vmm_user_space_count()`, `vmm_user_frame_count()`, `pipe_live_count()`,
`heap_used_bytes()`, `fd_total_open_files()`, `process_live_count()`,
`thread_live_count()` and `scheduler_blocked_count()` against the baselines it
captured before the first process existed — panicking on any leak. The boot
test re-asserts the printed totals: `3 churn rounds, 27 processes, 0 leaked
spaces, frames, pipes, descriptors or heap`, `92 threads created, 92 reaped, 0
ready`, `89 processes created, 83 reaped cleanly, 6 killed by their own fault,
29 refused`, and `0 spaces, 0 frames, 0 open fds, 0 pipes, 0 blocked threads`.
Nothing is reset to make those numbers work; they are cumulative for the whole
boot.

The same run checks the hardware discovery: at least 8 Limine structures
reserved, the heap still free after its self-test, at least 3 ACPI tables and
1 CPU parsed from the MADT, and at least 3 PCI devices enumerated. Both
firmware logs must also show the PS/2 controller, keyboard and mouse coming
up and the driver's own decode self-test passing.

Storage is verified from the same logs. `scripts/mk-testdisk.sh` builds a
64 MiB FAT32 image with one 8.3 file (`/HELLO.TXT`, 27 bytes) using mtools,
and QEMU attaches it as an AHCI disk. Both firmware tests require the AHCI
controller and disk to be detected (with at least 100,000 sectors), the FAT32
volume to mount, and the kernel to read the file and report
`VFS test : /HELLO.TXT 27 bytes, contents match`. The kernel also prints the
volume geometry it parsed and the disk model it read with IDENTIFY, so a
driver that merely guessed cannot pass.

`scripts/test-input.sh` then boots a dedicated entry with input tracing on,
waits for the kernel to idle, and drives QEMU's monitor: `sendkey a`,
`sendkey shift-b`, `mouse_move` and `mouse_button`. The test passes only when
the log contains `key 'a' down`, `key 'B' down` and mouse events with the left
button pressed and released — which requires QEMU's PS/2 device, IRQ1/IRQ12,
the PIC cascade, the IDT dispatch and the EchOS decoder to all work in order.

`scripts/test-shell.sh` then boots the fifth entry (`echos.shell=1`), waits for
the user-space shell's prompt, and types into it through the same monitor:
`help`, `echo hello shell`, `pwd`, `ls /`, `cat /HELLO.TXT`, `cd /BIN`, `ls`,
`ps`, `mem`, `uptime`, `hello`, `nosuchcommand`, `inputtest`, `exit`. Each step
waits for output only that command can produce (the real directory listing, the
real frame counts, the kernel's own `up N s`, HELLO's ring 3 banner, the
`cannot execute (2)` from the failed `exec`), and INPUTTEST must block on
`read()` until two separately injected lines arrive — which proves the whole
IRQ1 → raw queue → line assembly → wakeup → syscall path. The script requires
the session to end with status 0, no panic and no spurious `input closed`.

Finally `scripts/test-exceptions.sh` builds a copy of the ISO whose Limine
config auto-selects the `exception self-test` entry
(`cmdline: echos.selftest=exception`). The kernel writes to an unmapped
address on purpose, and the test requires the page-fault handler to report
vector 14, the error code, CR2, the present/kernel-mode decode and a clean
panic with no triple fault. It then boots the `unexpected-vector` entry,
which raises vector 48 with `int $48`: the log must name vector 48 and panic,
never count it as the APIC's spurious vector.

Memory is asserted from the same serial logs. Both firmware tests require the
PMM frame counts, the VMM line (4-level paging, CR3, page-table count, NX) and
the `VMM test` line, which is printed only after a frame was allocated, mapped
at a fresh virtual address, written, read back, unmapped and returned — on the
kernel's own page tables, not the bootloader's.

Required banner (the Milestone 2 acceptance target):

```text
=================================
EchOS v0.1
Bootloader: Limine
Architecture: x86_64
Firmware: Detected
Memory: Detected
Framebuffer: Detected

Kernel initialization complete.

EchOS is running.
```

The boot report after a verified BIOS run (`build/serial-bios.log`, excerpted:
the banner, the hardware report and the repeated per-application lines are
elided where marked):

```text
GDT         : loaded (CS 0x08, DS 0x10, user segments, TSS 0x28)
IDT         : 256 vectors installed (0-31 exceptions, 32-47 IRQ, IST1)
PMM         : 130910 frames total, 130021 free (507 MiB usable)
VMM         : 4-level paging, CR3 0x0000000000100000 (13 tables, NX on)
VMM test    : frame 0x000000000010d000 at 0xfffffffff0000000, read back OK
Heap        : 64 KiB mapped at 0xffffffffa0000000, 64 KiB chunks on demand
ACPI APIC   : 1 CPU(s), 1 enabled, 1 I/O APIC, local APIC 0x00000000fee00000
PCI         : 6 devices on 1 bus(es), config mechanism #1
Disk        : QEMU HARDDISK, 131072 sectors (64 MiB), LBA48
FAT32       : volume ECHOS, 512-byte sectors, 512-byte clusters, 129022 clusters
VFS test    : /HELLO.TXT 27 bytes, contents match
PIT         : channel 0, 100 Hz (divisor 11931, mode 3)
PS/2 test   : scancode translation and mouse packet decode OK
... boot banner, tick check and the Thread/Sleeper interleaving ...
Scheduler : all threads finished, 3 created, 3 reaped, 0 ready
Scheduler : thread stacks reclaimed, heap back to 192 bytes
ELF test    : 32 invalid images rejected, 3 valid images loaded, page permissions checked
User mode   : ELF64 loaded from FAT32 through the VFS, entered in ring 3, int 0x80 (DPL 3)
Process 1   : /BIN/HELLO.ELF, cr3 0x0000000000121000, entry 0x0000000000400488, rsp 0x00007fffffffef20
HELLO: hello from a native EchOS ELF64 program
HELLO: entered at the ELF entry point, running in ring 3
User exit   : thread "hello" exited with code 0 after 2 ticks
Process 1   : exited with status 0
... ARGVTEST, FILETEST, PROCESS.ELF and the deliberate FAULTTEST fault ...
Isolation   : 2 spaces, 0x0000000000400184 -> frames 0x0000000000122184 / 0x0000000000130184
Isolation   : both spinners exited 0 after spinning in ring 3
Reject      : 5 refusals, no address space, frame or descriptor left behind
Lifecycle   : fork, exec, wait, pipes, sleep, process info and directories from ring 3
Process 23  : /BIN/FORKTEST.ELF, cr3 0x0000000000121000, entry 0x0000000000400488, rsp 0x00007fffffffef20
FORKTEST: parent pid 23
FORKTEST: parent sees child pid 24, page still 100
FORKTEST: child pid 24 ppid 23, page 100 -> 999
FORKTEST: collected pid 24 status 42
FORKTEST: 3 children forked and collected, memory private, statuses intact
EXECTEST: running as pid 28
EXECTEST: exec /BIN/MISSING.ELF refused with errno 2, still running
EXECTEST: exec /BIN refused with errno 21, still running
EXECTEST: exec /BIN/NOTELF.TXT refused with errno 8, still running
EXECTEST: /BIN/HELLO.ELF ran as pid 29, exit 0
EXECTEST: exec kept pid 31 and ppid 28
EXECTEST: exec is transactional, keeps identity, and reports every failure
WAITTEST: blocking wait collected pid 34 after 12 ticks, status 33
WAITTEST: collected the zombie child 35 with status 7
WAITTEST: blocking wait, zombies, ECHILD and multi-child order all correct
PIPETEST: ordering and partial reads correct
PIPETEST: end of file after the write end closed
PIPETEST: EPIPE when the reader is gone
PIPETEST: 2000 bytes through a 1024-byte pipe, blocking both ways
SLEEPTEST: sleep_ticks(0) returned after 0 ticks
SLEEPTEST: sleep_ms(50) took 5 ticks
SLEEPTEST: durations, rounding, zero sleep, yield and wake order correct
PROCESSTEST: child sees 2 processes, parent blocked
PROCESSTEST: process table and memory counters are consistent
DIRTEST: root has 5 entries
DIRTEST: /BIN has 19 entries
DIRTEST: nested directory has DEEP.TXT (27 bytes), /LEVEL1 has 1 entries
DIRTEST: enumeration and every error path correct
ORPHANTEST: child 47 finished after the parent exited
Dir check   : 5 root entries, /EMPTY empty, nested file 27 bytes, long name found
... the same SHELL.ELF binary runs help, echo, pwd, ls, cat, ps, mem,
    uptime, cd, hello and a missing command through -c ...
Lifecycle   : 3 churn rounds, 27 processes, 0 leaked spaces, frames, pipes, descriptors or heap
Scheduler : 92 threads created, 92 reaped, 0 ready after the lifecycle tests
Syscalls    : 83 exit, 9 open, 150 read, 50 close, 38 getpid, 28 rejected, 3253 write, 4266 total, 456 getticks
User test   : 89 processes created, 83 reaped cleanly, 6 killed by their own fault, 29 refused
User test   : same virtual page in every space, separate frames, heap back to 192 bytes, 0 spaces, 0 frames, 0 open fds, 0 pipes, 0 blocked threads
Kernel idle: scheduler complete, timer running.
```
```

The interleaved `Thread 0` / `Thread 1` lines are the interesting part: neither
spinner ever calls `thread_yield()`, so only the timer can hand the CPU from
one to the other. Sleep durations are reported in ticks; at 100 Hz, 40 ms is
four ticks.

The `Process N` lines are the loader's own report: the path it resolved, the
CR3 of the new space, the entry point it read out of the ELF header and the
stack pointer it built. The `HELLO:` lines are the program's output through
`SYS_WRITE`, and `exited with status 0` is the status the kernel read back from
the process slot after the thread was reaped — HELLO does not print it.

`Process 4` is the interesting one: `PROCESS: pid 4` came back from
`SYS_GETPID`, the sum is the program's own loop over 200000 integers, and
`unknown syscall 999 returned -38` proves the dispatcher rejects an unknown
number with `-ENOSYS` instead of falling through. It then exits 7 and the
kernel logs `exited with status 7`.

`Process 5` faults on purpose: FAULTTEST opens a descriptor, then *writes* to
address `0x1000`, which its space does not map. The `EXCEPTION 14` block is the
ordinary fault report (`cs=0x23` and `from user mode` say ring 3, `error=0x6`
says user + write + not present, `cr2` names the address), and `Process 5 :
killed by a user-mode exception, only that process` says what happened to it:
the thread was marked dead, its space, frames and open descriptor were released
by `process_release`, and the boot continued. The program's next line would have
said `SURVIVED THE FAULT`, so a kernel that resumed it fails the boot test.

The isolation pair follows: two copies of SPINNER.ELF report the same virtual
entry point and the same stack address translating to *different* frames,
which the kernel checks pairwise before starting them and panics if it is not
true. They then spin long enough to be preempted twice in ring 3 (23 and 32
ticks) and exit 0. The boot test gets the expected entry point from the
built ELF with `readelf` and the expected `/BIN` count from the FAT image
with `mdir`.

The five `Reject` lines are the loader refusing a missing path, a directory, a
text file, a truncated header and a segment that points past the end of its
file, each with the reason it was refused and each leaving no address space,
frame or descriptor behind.

Frame counts and load addresses vary slightly between boots because Limine
places its own structures differently, and the sleep durations vary by a tick
or two with interrupt timing; the test asserts minimums and ranges, not these
exact values.

Under OVMF the same kernel reports `Firmware : UEFI (64-bit)` and a different
physical load address. The framebuffer console itself was checked with a QEMU
`screendump` of the running guest:

![EchOS booting in QEMU, framebuffer console](documentation/screenshots/qemu-bios-framebuffer.png)

A prebuilt image from the verified build is at `dist/echos.iso` (BIOS + UEFI,
5.2 MiB); `make release` rebuilds it from source and refreshes
`SHA256SUMS` at any time.

Testing honesty: boot has been verified **in QEMU only**. No physical
hardware has been tested, so hardware compatibility is not claimed. The
kernel is not yet loadable on real machines with Secure Boot enabled.

---

## Developer assistant

`scripts/ai-assist.py` is a host-side helper for working on the tree. It is not
part of the kernel and is not built into the ISO: it asks an OpenAI-compatible
model about the sources through the
[RouterPlus](https://app.routerplus.com/docs/agent-integration) gateway, and it
reads the key from the environment, never from the repository.

```sh
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt     # the openai SDK, pinned
export ROUTERPLUS_API_KEY=...                           # see .env.example
.venv/bin/python scripts/ai-assist.py -f documentation/ARCHITECTURE.md \
    "how does a copy-on-write fault prove the frame refcount?"
```

Base URLs and model ids live in one table in the script. The default provider is
`routerplus`; `--provider openai` (or `ECHOS_AI_PROVIDER=openai`) sends the same
request to the endpoint used before, so switching back is one flag. `-f` appends
source or documentation files as context, `--model` / `ECHOS_AI_MODEL` override
the model id, and `--max-tokens` is checked against the model's output ceiling.
Every request sends `max_tokens`; the gateway route, `usage.cost` and
`x-request-id` go to stderr, and a failure switches on the gateway's `error_type`
and stops instead of stacking retries on top of the SDK's own.

---

## Repository layout

```text
boot/                 Limine configuration and (fetched) boot files
kernel/
  arch/x86_64/        entry stub, GDT/TSS, local APIC
  interrupts/         IDT + ISR stubs, PIC, PIT
  boot/               Limine request table and boot-structure reservation
  mm/                 frame allocator, VMM, kernel heap
  sched/              threads, scheduler, wait channels, context switch
  proc/               processes, states, fork/exec/wait, ELF64 loader and tests
  ipc/                1024-byte pipe objects and their blocking ring buffer
  syscall/            int 0x80 gate, dispatch, argument validation
  fs/                 VFS, FAT32 (8.3 + long file names), descriptors, readdir
  drivers/            serial, framebuffer console, console input, ACPI, PCI,
                      PS/2, block, AHCI
  lib/                kprintf, panic
  gfx/                bitmap font data
  include/echos/      public kernel headers
include/echos/abi.h    the one authoritative user/kernel contract: syscall
                       numbers, error codes, stack layout and size limits
user/                 the native user-space tree, built by scripts/build-user.sh
  user.ld             linker script (static ET_EXEC, phdrs inside the first
                      segment so AT_PHDR is always mapped)
  include/echos/      user-space headers (types, unistd, runtime)
  runtime/            _start, syscall stubs, print/format helpers, exit
  bin/                SHELL, FORKTEST, EXECTEST, WAITTEST, PIPETEST, INPUTTEST,
                      SLEEPTEST, PROCESSTEST, DIRTEST, ORPHANTEST, HELLO,
                      FILETEST, ARGVTEST, FAULTTEST, PROCESS, SPINNER
linker/               kernel x86_64 linker script
scripts/              toolchain bootstrap, Limine fetch, ISO build, QEMU, tests,
                      the host-side LLM assistant
tests/expected/       required boot output per firmware path
documentation/        architecture, status dashboard, development log

Planned subsystems (SMP, copy-on-write, signals, filesystem writes, networking,
a desktop, a package manager) are described in
[documentation/ARCHITECTURE.md](documentation/ARCHITECTURE.md). Directories
are created when the subsystem is actually implemented, not before.

---

## License

MIT — see [LICENSE](LICENSE). The vendored `include/limine.h` and the Limine
bootloader binaries keep their own licenses (BSD-2-Clause); the bitmap font in
`kernel/gfx/font8x8_basic.h` is public domain (Daniel Hepper).
The desktop font atlas is derived from Liberation Sans and Liberation Mono
under the [SIL Open Font License 1.1](user/assets/OFL.txt).
