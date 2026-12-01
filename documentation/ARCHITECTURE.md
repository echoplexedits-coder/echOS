# EchOS architecture

Target: x86_64 (AMD64), general-purpose desktop operating system.
Kernel model: modular monolithic, higher-half, freestanding C17 + assembly.
Boot: Limine boot protocol, base revision 6, one kernel for BIOS and UEFI.

## Layer model

```text
applications
desktop environment
userspace services (session, display, audio, network, notifications, packages)
system call interface
kernel subsystems (scheduler, VFS, IPC, security, device model)
hardware abstraction layer
EchOS kernel
Limine bootloader
firmware: legacy BIOS or UEFI
hardware
```

Only the lower three layers plus part of the kernel subsystem layer, the system
call interface and a handful of native applications exist today. Each new layer
is added only when it can be built and tested.

## Current implementation (Milestone 11)

### Boot sequence

1. Firmware initialises the machine and finds the boot medium.
   - BIOS: El Torito entry `boot/limine/limine-bios-cd.bin`, then
     `/boot/limine/limine-bios.sys`.
   - UEFI: El Torito entry `boot/limine/limine-uefi-cd.bin`, with
     `/EFI/BOOT/BOOTX64.EFI` as the fallback loader.
2. Limine reads `/boot/limine.conf`, loads `/boot/echos.elf` as an ELF64
   higher-half binary and applies the Limine protocol.
3. Limine enters `_start` in long mode, paging on, flat GDT loaded,
   interrupts masked, `RFLAGS = 0x2`, no IDT.
4. `_start` (`kernel/arch/x86_64/entry.S`) switches to a 64 KiB kernel stack
   in `.bss` and calls `kmain`.
5. `kmain` (`kernel/main.c`) checks the Limine base revision, reads the boot
   information and brings up serial and the framebuffer console.
6. It installs the GDT/TSS and the IDT, then builds the frame allocator from
   the boot memory map and reserves every Limine structure the kernel keeps
   reading, builds its own page tables, maps the framebuffer into them and
   loads the new PML4 into CR3. The VMM self-test then allocates a frame,
   maps it, writes and reads a pattern through it, unmaps it and releases it.
7. It maps the kernel heap and runs its self-test, then discovers the ACPI
   tables (RSDP → RSDT/XSDT → MADT/MCFG) and enumerates the PCI bus.
8. It brings up the AHCI controller, registers its SATA disk as a block
   device, parses and mounts the FAT32 volume at `/`, and reads and verifies
   `/HELLO.TXT` through the VFS.
9. The local APIC (through the VMM's device window), the PIC and the PIT come
   up, then the PS/2 controller, keyboard and mouse (self-test, scancode
   setup, IRQ1/IRQ12 and the IRQ2 cascade unmasked) and their decode
   self-test.
10. The banner and boot report are printed, interrupts are enabled and the
    kernel confirms that IRQ0 delivers real ticks before idling in a `hlt`
    loop.
11. The scheduler is initialised: the running context becomes the boot/idle
    thread. Three kernel threads are created on 8 KiB stacks — two spinners
    that never yield and one sleeper. IRQ0 drives them: `scheduler_tick()`
    wakes expired sleepers and flags the end of the 10-tick slice, and
    `scheduler_preempt()` switches threads once the slice is used up. The
    idle thread sleeps in `hlt` until the next interrupt and then yields
    immediately, so it never holds a full slice; the kernel prints the reap
    count and reaches its final idle loop when every worker has finished.

### Kernel image layout

`linker/x86_64.ld` links the kernel at `0xffffffff80000000` — the address
Limine maps executables at on x86_64 — with three page-aligned PT_LOAD
segments so per-segment permissions stay possible (R-X text, R-- rodata
including the Limine requests, RW- data/bss).

The Limine request structures live in a dedicated `.limine_requests` output
section between the start and end markers, which keeps them inside the
loaded image and out of the discarded sections.

The script also exports `__kernel_start`, `__rodata_start`, `__data_start`
and `__kernel_end`. The VMM uses them to map each section with its own
permissions and to derive the physical extent of the image from Limine's
physical/virtual load bases.

### Boot information

Requests issued through Limine: bootloader info, firmware type, memory map,
HHDM offset, framebuffer, executable address, executable command line and the
RSDP. They are defined once in `kernel/boot/bootinfo.c`; base revision 6 is
required, `LIMINE_BASE_REVISION_SUPPORTED` is checked before anything else,
and an unsupported revision panics rather than continuing on assumptions.

Memory totals come from summing `LIMINE_MEMMAP_USABLE` entries and from the
highest `base + length` in the map, not from a guess.

Limine answers with HHDM virtual pointers. `bootinfo_reserve()` translates
those back to physical addresses and marks every response, pointer array,
memmap entry and string (bootloader name/version, command line) used by the
kernel as reserved in the frame allocator. This closes a Milestone 4 gap
where the virtual pointer was passed to `pmm_reserve()` and clamped away, so
nothing was actually reserved.

### Output

- `kernel/drivers/serial.c`: polled 16550 UART on COM1 at 115200 8N1, with a
  loopback self-test and bounded transmit waits so a missing UART cannot hang
  the kernel. `\n` is expanded to CRLF.
- `kernel/drivers/console.c`: linear framebuffer text console, 8x8 glyphs at
  2x scale, colour packing derived from the framebuffer's channel masks.
  Requires a 32 bpp RGB framebuffer; otherwise it stays inert and logging
  continues over serial.
- `kernel/lib/kprintf.c`: `%s %c %d %i %u %x %X %p %%`, optional width and
  zero padding, `l`/`ll` length modifiers. Output is duplicated to serial and
  framebuffer.

### Interrupts and time

- **GDT/TSS** (`kernel/arch/x86_64/gdt.c`): seven descriptors — null, kernel
  code/data, user data/code (user data before user code so SYSRET works
  later), and a two-slot 64-bit TSS. The TSS has no I/O bitmap and provides
  `rsp0` for future ring transitions plus IST1 for the double-fault stack.
  Interrupts are still off while `lgdt`/`ltr` run, and CS/SS are reloaded with
  a far return and segment moves.
- **IDT** (`kernel/interrupts/idt.c`, `isr.S`): 256 gates. Vectors 0-31 are
  exceptions, 32-47 the remapped IRQs, 48-254 a panic stub, 255 the APIC
  spurious vector (counted, no EOI). Every stub pushes a fake error code when
  the CPU does not, so the C frame has one shape:
  `r15..rax, vector, error, rip, cs, rflags, rsp, ss`.
  The double-fault gate runs on IST1. Page faults additionally report CR2 and
  the present/write/user bits of the error code.
- **PIC** (`kernel/interrupts/pic.c`): remapped to 0x20-0x2F with the standard
  ICW sequence, then everything is masked except IRQ0. The PS/2 driver opens
  IRQ1, IRQ2 (cascade) and IRQ12 once it has configured its devices.
- **Local APIC** (`kernel/arch/x86_64/apic.c`): Limine's entry state masks all
  LVT entries, which includes LINT0 — the virtual-wire input a PIC interrupt
  needs. The kernel therefore enables the APIC, clears TPR, sets LINT0 to an
  unmasked ExtINT input and masks LINT1. Without this the PIC raises IRQ0
  into an IRR bit that is never acknowledged.
- **Device MMIO** goes through the VMM's device window (see Memory); the
  Milestone 3 bootstrap mapping has been deleted.
- **PIT** (`kernel/interrupts/pit.c`): channel 0, mode 3, divisor
  `1193182 / frequency` (11931 for 100 Hz). The IRQ0 handler increments a
  `volatile` tick counter, sends EOI to the PIC (and the APIC), and the kernel
  measures ticks by idling in `hlt` — so the count is real hardware/emulator
  time, not a loop counter.
- **Failure handling** still ends in `panic()`, which now prints register
  state for exceptions. Testing a panic is possible without weakening it: the
  ISO carries a second Limine entry whose command line asks the kernel to
  write to an unmapped address, and `make test-exceptions` boots that entry
  and checks the page-fault report.

### Memory

Two pieces exist, both compiled from the boot memory map:

- **Frame allocator** (`kernel/mm/pmm.c`). One bit per 4 KiB frame over the
  first 64 GiB of physical address space (a 2 MiB bitmap in `.bss`). Init
  marks every frame in use and then releases only `LIMINE_MEMMAP_USABLE`
  ranges, so reserved areas, bad memory and MMIO holes can never be handed
  out; the low 1 MiB, the kernel image and the memory-map structures are
  reserved explicitly. `bootinfo_reserve()` then reserves all remaining
  Limine structures in physical frames (HHDM pointers are translated first).
  Allocation is first-fit with a moving search hint; `pmm_alloc_frame()`
  returns a physical address, or 0 when memory is exhausted.
- **Virtual memory manager** (`kernel/mm/vmm.c`). Builds a fresh 4-level
  hierarchy from allocator frames (no editing of the bootloader's tables, no
  recursive mapping: page-table frames are reached through the HHDM while the
  old tables are still live), then loads it into CR3 with `vmm_activate()`.
- **Kernel heap** (`kernel/mm/heap.c`). A dedicated 512 MiB virtual range at
  `0xffffffffa0000000`, below the device window. Memory is added in 64 KiB
  chunks: each page is a frame from the allocator, mapped writable and
  non-executable, so unused heap costs no RAM. Within the range, allocation
  uses an address-ordered, doubly-linked list of boundary-tagged blocks;
  `kmalloc` splits a first-fit free block, `kfree` merges it with its
  neighbours immediately, and `krealloc` shrinks in place or copies. The
  header lives in the mapped memory, no separate metadata table exists.

What the new address space contains:

- the kernel image, page by page, with the permissions the linker script
  describes: text read-execute, rodata and `.limine_requests` read-only and
  non-executable, data/bss writable and non-executable;
- a direct map (HHDM) of every RAM region in the boot memory map, at
  `hhdm_offset + physical`, using 2 MiB pages for the aligned interior of a
  region and 4 KiB pages for its unaligned edges — so the map never spills
  into a neighbouring MMIO hole. `LIMINE_MEMMAP_RESERVED` (which is where
  firmware MMIO apertures live), bad memory and the framebuffer aperture are
  deliberately not direct-mapped;
- the framebuffer, mapped at the exact virtual address Limine reported, with
  `PWT`/`PCD` so console writes bypass the cache;
- device MMIO in a 512 MiB window at `0xffffffffc0000000`, allocated by
  `vmm_map_mmio()`. The local APIC page is the first user, which is exactly
  what the deleted bootstrap mapping used to do.

NX is enabled through `EFER.NXE` when the CPU reports it (CPUID
`0x80000001:EDX[20]`); the flag is dropped from mappings on CPUs without it.
`CR0.WP` is set so read-only pages are read-only in ring 0 too. Only 4-level
paging is built: if CR4.LA57 is set, `vmm_init()` refuses and the kernel
panics rather than running on tables it does not understand.

Boot-time proof is part of the normal image, not a special build: the kernel
allocates a frame, maps it at `0xfffffffff0000000`, writes a marker, reads it
back, checks `vmm_virt_to_phys()`, unmaps the page and frees the frame, and
prints `VMM test` only if all of that succeeded. The boot tests require that
line on both firmwares.

The heap is proven the same way: three differently sized allocations are
written with distinct patterns, freed out of order, a fourth allocation is
made from the coalesced space, the surviving block is checked byte by byte,
and the heap must report zero used bytes and its original free size at the
end. A leak, lost coalescing or a corrupted neighbour panics.

### Hardware discovery

- **ACPI** (`kernel/drivers/acpi.c`). Limine supplies the RSDP address (HHDM
  virtual); it is translated to physical and mapped through the device window
  with its byte offset preserved, because on BIOS the RSDP sits at
  `0x000f52c0` inside reserved low memory that the HHDM does not cover. The
  RSDP signature and checksum (plus the extended checksum for revision 2+)
  are validated, then the RSDT or XSDT is walked, every table re-mapped and
  checksum-checked, and the MADT parsed record by record for CPU, enabled-CPU
  and I/O APIC counts and the local APIC address. MCFG is parsed for its ECAM
  base and segment count. Tables are never trusted by offset: each record's
  own length field advances the cursor and malformed lengths stop parsing.
- **PCI** (`kernel/drivers/pci.c`). Configuration mechanism #1 through ports
  `0xCF8`/`0xCFC`, which q35 provides under both firmwares. All 256 buses and
  32 slots are probed; function 0's header type decides whether functions
  1–7 are scanned, and found devices are recorded (vendor, device, class,
  revision, header type) up to a fixed table of 128 for later drivers. The
  scan reported 6 devices on one bus under both SeaBIOS and OVMF.

### Input

- **PS/2 controller** (`kernel/drivers/ps2.c`). Disables both ports, drains
  the firmware's bytes, runs the controller self-test (`0xAA` → `0x55`) and
  the keyboard/aux interface tests, then sets interrupt bits for IRQ1 and
  IRQ12, enables both clocks and leaves controller translation on.
- **Keyboard.** The device is set to scancode set 2 and the controller
  translates to set 1, the combination real keyboards and USB-legacy
  emulation support; setting the device to set 1 *and* translating would
  garble the stream. The decoder tracks left/right shift, Ctrl, Alt, Caps Lock
  and Num Lock, maps the US layout (shifted symbols, letters with Caps Lock),
  handles the `0xE0` prefix for arrow/right-modifier keys, and queues press
  *and* release events with modifiers and an ASCII character for printing
  keys.
- **Mouse.** Defaults, sample rate 100, resolution 8 counts/mm, streaming
  enabled. The IntelliMouse sample-rate sequence (200/100/80) is used to ask
  for 4-byte wheel packets; a plain mouse stays on 3-byte packets. Deltas are
  sign-extended from flags byte 0, buttons and overflow bits are decoded, and
  the first byte must carry the always-one bit or the decoder resynchronises.
- **Interrupts.** IRQ1 and IRQ12 both drain the shared output buffer in a
  loop; the status register's AUX bit routes each byte to the right decoder.
  This matters when a mouse packet and a key press arrive together: a single
  read per interrupt would leave bytes behind and eventually desynchronise
  the mouse. IRQ2 is unmasked as well, because the slave PIC's IRQ12 can
  reach the CPU only through the master's cascade line.
- **Events.** Keyboard and mouse events go into separate 64-entry ring
  buffers (single producer in the interrupt handler, single consumer in the
  main loop) with drop counters. Nothing consumes them yet; the input test
  enables a trace mode that logs each event so the IRQ path can be verified
  from outside the guest.

### Storage

Three layers, bottom-up:

- **Block devices** (`kernel/drivers/block.c`, `echos/block.h`). A tiny
  registry of driver-owned devices, each with a name, sector count and a
  `read(lba, count, buffer)` operation in 512-byte sectors. Filesystems know
  nothing about PCI or AHCI.
- **AHCI** (`kernel/drivers/ahci.c`). Finds the PCI function with class
  01.06, enables memory space and bus mastering, maps BAR5 (32- or 64-bit)
  into the device window, sets `GHC.AE`, and brings up every implemented port
  whose `SSTS.DET` says a device is present. ATAPI signatures are skipped.
  Port start stops the engine, programs the command list and FIS receive
  bases, then sets `FRE` and `ST`. Commands are built in a single command
  table: a host-to-device FIS with a 48-bit LBA, one PRDT entry and a polled
  completion on `PxCI`. IDENTIFY DEVICE provides the model string and the
  LBA48 sector count; reads use READ DMA EXT (0x25), one sector per command.
  All DMA structures are 4 KiB-aligned static buffers whose physical
  addresses come from `vmm_virt_to_phys()`.
- **FAT32 + VFS** (`kernel/fs/fat32.c`, `kernel/fs/vfs.c`). The VFS keeps a
  mount table (longest-prefix match), resolves an absolute path component by
  component and hands out `vfs_node`s with `lookup`/`read`/`write` operations.
  FAT32 validates the BPB (512-byte sectors, FAT32 signatures, a plausible
  cluster count), follows FAT chains, walks directory entries and copies file data
  cluster by cluster through a static cluster buffer. Names are matched
  case-insensitively against the 8.3 form and, when present, against the long
  name reassembled from `0x0F` entries: each chain part carries a checksum of
  the short name it belongs to, the parts must arrive in descending order
  (`0x40 | n` down to 1), and the assembled name is discarded if the checksum
  does not match the short entry that follows it. Supports file creation,
  writing, appending, truncation, directory mutation, rename, unlink and sync.
  Mounted at `/`.

The boot test attaches a 64 MiB FAT32 image (created with
-`create-fat32.py` Python script) containing `/HELLO.TXT` and `/BIN/{HELLO,FILETEST,ARGVTEST,FAULTTEST,PROCESS,
-SPINNER}.ELF` plus three malformed fixtures. The kernel mounts it, reads
`/HELLO.TXT` through the VFS and compares every byte against the expected text
before printing `VFS test`, and the process demos load the executables through
the same path. `FAULTTEST.ELF` is longer than 8.3, so the loader only finds it
through the long-name chain - it lives on disk as `FAULTT~1.ELF`. A driver that
silently returns zeroes cannot pass.

- FAT32 cluster allocation, file write, truncation and directory mutation are
  supported. The OEM name was fixed from 9 bytes to 8 bytes to resolve BPB
  readback failures and 1-byte file size overflow. Disk image: test_disk.img
  (67108864 bytes, exact 64 MiB with correct BPB fields).

-SPINNER}.ELF` plus three malformed fixtures. The kernel mounts it, reads
-/HELLO.TXT through the VFS and compares every byte against the expected text
-before printing `VFS test`, and the process demos load the executables through
-the same path. `FAULTTEST.ELF` is longer than 8.3, so the loader only finds it
-through the long-name chain - it lives on disk as `FAULTT~1.ELF`. A driver that
-silently returns zeroes cannot pass.

#### Block-device contract

`block_read`/`block_write` validate the sector size, a non-NULL callback, a
non-zero capacity, and the whole `[lba, lba + count)` range (using
`count <= sector_count - lba`, never an addition that can wrap) before the
driver is called. A zero-sector request is a successful no-op; a NULL buffer or
out-of-range request returns false. A successful write means the driver's
command completed without an error bit; the AHCI driver keeps no write-back
cache. `block_flush` returns false when the device has no flush command, so a
filesystem treats false as "unknown", never as durable success. The AHCI driver
selects READ/WRITE DMA EXT (0x25/0x35, 48-bit FIS) or READ/WRITE DMA
(0xC8/0xCA, 28-bit address and 8-bit count) from the drive's IDENTIFY result,
and rejects an address beyond the drive's range before issuing anything.

#### Append and truncation semantics

`O_APPEND` is applied by the filesystem, not by the descriptor layer: fd_write()
calls `vfs_append()`, which dispatches to `fat32_append()`. That reads the file's
size from its directory entry under `fs_lock` and performs lookup, write and
metadata update as one locked operation, so two `O_APPEND` descriptors opened
before either wrote cannot choose the same position. The descriptor's cached
`node.size` is never used to pick an append offset.

Truncation publishes the new directory entry first (new size, and first cluster
when shrinking to zero), then detaches the old tail with an end-of-chain marker,
then frees the detached chain, then flushes. FAT32 has no journal, so this is
"leak, never dangle": a failure after the entry is published can leak clusters
but cannot leave a live file naming freed clusters. Allocation and chain walks
are bounded by the cluster count, so a cyclic or out-of-range chain is refused
rather than traversed forever.

#### Lock ordering

The storage stack uses one lock at a time, taken in this order and never nested
in the opposite direction:

1. `fs_lock` (`kernel/fs/fat32.c`) — serialises every FAT32 mutation and guards
   the static cluster/sector buffers. Taken with interrupts disabled; the disk
   is polled, and no operation sleeps while holding it.
2. VFS and descriptor structures — no lock of their own; they are reached from a
   single thread inside a syscall, which runs with interrupts disabled.

The AHCI driver is polled and issues one command at a time, so it needs no lock
of its own while the kernel is single-CPU. This is a single-CPU design; it is
documented as such and does not claim SMP correctness.

Known storage limits: FAT32 only (no FAT12/16 or exFAT), no partition tables,
no `..` traversal above the mount point, no journal (power loss can leak
clusters), no open-file retention on unlink, one filesystem mounted, one sector
per AHCI command, polled completion, no NCQ or hotplug.

### Scheduler and threads

- **Threads** (`kernel/sched/thread.c`, `echos/thread.h`). Each thread has an
  8 KiB stack (kmalloc'd), a saved context, a state and an optional wake tick.
  New threads start in `thread_trampoline`, which calls the entry function
  and then `thread_exit()`. `thread_current()` returns the running thread,
  `thread_yield()` calls `schedule()` and `thread_sleep_ms()` blocks for a
  number of milliseconds translated into timer ticks.
- **Context switch** (`kernel/sched/context_switch.S`). Saves the caller's
  callee-saved registers, stack pointer, return address and RFLAGS into the
  old thread's context, restores the new thread's, and jumps to its saved
  rip. Only callee-saved registers need saving because the switch happens at
  a normal C call boundary. RFLAGS is part of the context so that a thread
  switched in from inside the timer handler does not inherit "interrupts
  disabled": a brand new thread has `IF` set in its initial context.
- **One queue entry per thread**. `thread->next` is the ready-queue link *and*
  the zombie-list link, so a thread that appears on the ready queue twice is
  not merely untidy: re-appending it writes `next = NULL` over its own link and
  orphans every thread behind it. Those threads keep state `THREAD_READY` and
  never run again, which deadlocks any process waiting for one of them.
  `ready_append()` therefore removes any existing entry first, and `schedule()`
  does not re-queue the thread it just picked (`prev == next`). The 3-stage
  pipeline test in Milestone 14 is what exposed this: the shell was woken when
  its first child exited, lost from the queue, and waited forever while all
  three children sat as zombies.
- **Scheduler** (`kernel/sched/scheduler.c`). A singly-linked ready queue, a
  sleep list and a zombie list, plus the current thread. `schedule()` picks
  the head of the ready queue, puts the previous thread back on it (or on the
  zombie list if it died, or on neither if it blocked), and switches. Every
  list update runs with interrupts disabled, because IRQ0 can reach the same
  lists; `irq_save_disable()`/`irq_restore()` are the whole lock on one CPU.
- **Preemption.** IRQ0 calls `timer_tick()`, then `scheduler_tick()`, then
  sends the EOI, and only then `scheduler_preempt()`. The EOI comes first on
  purpose: the switch may keep the CPU away from the interrupted thread for
  many ticks, and the controller must be free to raise the next one. The
  timer sets `resched_pending` every 10 ticks (100 ms), and only a thread in
  the `RUNNING` state is ever preempted — a thread that was just woken is on
  the ready queue, not running.
- **Blocking on a wait channel.** `scheduler_block(channel)` marks the thread
  `BLOCKED`, records the channel it waits on and switches away; any thread can
  later call `scheduler_wake_all(channel)` to make every waiter ready again.
  This is what `wait`, pipe reads/writes and console reads use, and it never
  busy-spins: with only blocked user threads left, the idle thread runs `hlt`.
- **Sleeping.** `scheduler_block_current()` marks the thread `BLOCKED`, links
  it into the sleep list and switches away. `scheduler_tick()` returns every
  sleeper whose deadline has passed to the queue, at the *head*: it has
  already waited for its deadline, so queueing it behind a full round would
  add a whole round of latency to each sleep. A wake also requests a
  reschedule, so the sleeper runs within about one tick of its deadline -
  measured as 4-5 ticks for a 40 ms request at 100 Hz. If nothing else is
  runnable, the blocking thread idles in `hlt` until the tick that wakes it.
- **Reaping.** A thread that exits cannot free its own stack: the switch away
  from it happens on that stack. Dead threads therefore go on a zombie list,
  and a later `schedule()` from a different stack frees the stack and the
  control block, skipping the stack currently in use. `scheduler_reap_all()`
  lets the idle thread drain the list before it reports.
- **Idle thread.** The context that calls `scheduler_init()` becomes thread 0
  and is never destroyed. Its loop is `hlt` followed by `thread_yield()`: it
  wakes on the next interrupt and hands the CPU straight back, so an idle
  thread never burns a whole slice. This also guarantees that a running
  worker always implies a thread that can be resumed when it exits.

Known scheduler limits: no priorities, no per-thread accounting, no CPU
  affinity; a woken sleeper jumps the queue rather than being scheduled by
  policy; the design assumes exactly one CPU; a thread has exactly one address
  space, and switching it is not atomic with the switch of the stack.

### Address spaces

- **Address spaces** (`kernel/mm/vmm.c`, `echos/vmm.h`).
  `vmm_create_space()` allocates a fresh PML4 and copies the kernel space's
  entries 256-511 into it. The lower half starts empty, so nothing in ring 3
  can see the kernel, and every process keeps the same kernel mappings because
  those PML4 entries point at the *same* PDPT frames. That sharing is the
  invariant the whole design rests on: the kernel half must be mapped before the
  first space is created, and nothing may allocate a new PDPT or PD frame for
  the kernel half afterwards. New kernel mappings into existing tables - the
  heap does this every time it grows a chunk - are therefore visible in every
  space without a per-space update.
  `vmm_space_map_page()` maps a page for a given space, `vmm_space_translate()`
  walks it, `vmm_space_user_range()` answers "is this whole user buffer mapped
  and user-accessible here?", `vmm_space_page_flags()` returns the permissions
  a mapping ended up with (used by the loader's own tests) and
  `vmm_space_destroy()` frees the user frames and the page-table frames below
  the shared kernel half.

### ELF64 loader

`kernel/proc/elf.c` implements a two-phase loader for static `ET_EXEC` images.
Phase one (`elf_validate`) reads the whole file through a callback-based
`struct elf_source` - the production source is the VFS document, the tests plug
in an in-memory buffer or a deliberately failing source - and never maps
anything. Phase two (`elf_load`) maps segments and copies bytes; every failure
path destroys the partial space it created.

Validation, in the order the checks run:

| Check | Rejection |
| --- | --- |
| file shorter than an `Elf64_Ehdr` | `ELF_ERR_TRUNCATED` |
| ident magic `\x7fELF` | `ELF_ERR_MAGIC` |
| `EI_CLASS` is `ELFCLASS64` | `ELF_ERR_CLASS` |
| `EI_DATA` is `ELFDATA2LSB` | `ELF_ERR_DATA` |
| `EI_VERSION` is `EV_CURRENT` | `ELF_ERR_IDENT_VERSION` |
| `EI_OSABI` is System V or Linux | `ELF_ERR_OSABI` |
| `e_version` is `EV_CURRENT` | `ELF_ERR_VERSION` |
| `e_machine` is `EM_X86_64` | `ELF_ERR_MACHINE` |
| `e_type` is `ET_EXEC` | `ELF_ERR_TYPE` |
| `e_ehsize` is 64 | `ELF_ERR_HEADER_SIZE` |
| `e_phentsize` is 56 | `ELF_ERR_PHENT_SIZE` |
| `e_phnum` 1..64, phdr table inside the file | `ELF_ERR_PHDR_COUNT`, `ELF_ERR_PHDR_RANGE` |
| file at most `ELF_MAX_FILE_SIZE` | `ELF_ERR_TOO_LARGE` |
| no `PT_INTERP` / `PT_DYNAMIC` | `ELF_ERR_DYNAMIC` |
| at least one `PT_LOAD` | `ELF_ERR_NO_SEGMENTS` |
| per segment: `p_filesz <= p_memsz`, `p_offset + p_filesz` inside the file, `p_vaddr + p_memsz` inside `[0x400000, 0x40000000)` without 64-bit wrap, `p_align` 0 or a power of two, `p_offset % p_align == p_vaddr % p_align` | `ELF_ERR_SEGMENT_SIZE`, `_SEGMENT_RANGE`, `_ALIGN`, `_ADDRESS`, `_OVERFLOW` |
| segment flags use only `PF_R`/`PF_W`/`PF_X`, no segment is both `PF_W` and `PF_X` | `ELF_ERR_FLAGS`, `ELF_ERR_WX` |
| at most `ELF_MAX_SEGMENTS` loadable segments, at most `ELF_MAX_IMAGE_PAGES` pages in total | `ELF_ERR_TOO_MANY_SEGMENTS`, `ELF_ERR_TOO_LARGE` |
| no two segments claim the same byte | `ELF_ERR_OVERLAP` |
| entry point lies inside the file-backed part of an executable `PT_LOAD` | `ELF_ERR_ENTRY` |
| no page ends up writable and executable through the union of two segments | `ELF_ERR_WX` |
| every page the image needs is unmapped in the target space | `ELF_ERR_SPACE` |

Nothing from the file is trusted: sizes, counts and addresses come from the
header, are range-checked against the file length *and* the load window, and
each addition is written so it cannot wrap (`a > limit - b` form). Two segments
sharing a page get the union of their permissions, and a union that is both
writable and executable is refused rather than silently mapped `RWX`.

Mapping (`elf_load`): every segment is mapped page by page from
`p_vaddr & ~0xFFF` to the last page of `p_vaddr + p_memsz`. Each page's `PTE`
takes `USER` plus `WRITABLE` when `PF_W` and `NX` when not `PF_X`; a file page
is filled by copying `p_filesz` bytes through the HHDM, and the remainder of a
page plus every page beyond `p_filesz` is zeroed, so BSS is zero by
construction and no frame ever exposes the previous owner's data. Frames come
from the shared frame allocator and are zeroed before use.

`AT_PHDR`/`AT_PHNUM`/`AT_PHENT` are only advertised when the program-header
table itself lies inside a mapped, readable, user-accessible segment, because a
static program that iterates its own headers would otherwise take a fault on a
pointer the kernel claimed was valid. `user/user.ld` therefore uses
`FILEHDR PHDRS` to place the table inside the first `PT_LOAD`.

The loader is exercised at every boot by `kernel/proc/elf_test.c`: 32 malformed
images (magic, class, endianness, version, machine, type, header size, phdr
size/count/offset, truncated header, missing `PT_LOAD`, `PT_INTERP`,
`PT_DYNAMIC`, each segment size/offset/alignment/address/overflow case,
`W+X` flags, `W+X` union across two segments, entry outside text, non-empty
space) plus three valid layouts checked for exact bytes, zeroed BSS, page
permissions, shared-page unions, a mid-copy source failure and the
`AT_PHDR`-unmapped case. Every case runs against a frame and space baseline.
A file whose size claims bytes the disk cannot deliver is rejected during the
copy (`ELF_ERR_SOURCE`) - that is the corrupt-cluster-chain case, and it is
tested with a source that lies about its length.

### Initial user stack

The stack builder in `kernel/proc/process.c` first maps the whole 16 KiB
window at `0x7FFFFFFFFFF000` (`USER_STACK_BASE`..`USER_STACK_TOP`, writable,
non-executable, zeroed) and then fills the top of it downwards. Strings are
copied first, highest address last; then the pointer block is laid out
immediately below them, so rsp points at `argc` and the strings sit above the
block. Reading from rsp upwards:

```text
rsp -> [ argc ][ argv[0..argc-1] ][ NULL ][ envp[0..envc-1] ][ NULL ]
       [ auxv pairs ... ][ AT_NULL 0 ]
       [ 0 or 8 bytes of padding to reach a 16-byte boundary ]
       [ argv strings, envp strings ]
       USER_STACK_TOP
```

`rsp` is 16-byte aligned so that the `_start` prologue in `user/runtime/crt0.S`
can `and rsp, -16` without moving away from the argument block, and
`_start` passes `argc`, `argv` and `envp` to `main` in `rdi`, `rsi`, `rdx`.
The initial data (strings, pointer arrays, auxv) is confined to
`USER_STACK_HEADROOM` - the top 12 KiB of the window are reserved for the
builder, so at least 4 KiB of the mapped stack is always left for the program
itself. Below `USER_STACK_BASE` nothing is mapped, so a program that recurses
past the window takes a page fault in its own space instead of quietly walking
into whatever the kernel mapped next. If the strings and arrays do not fit,
`process_create` fails with `PROCESS_ERR_STACK` before the thread exists - they
are never truncated.

Auxv entries, in this order: `AT_PHDR`, `AT_PHENT`, `AT_PHNUM` (only when the
table really is mapped and user-readable), `AT_PAGESZ` (4096), `AT_BASE` (0 -
there is no interpreter), `AT_ENTRY`, and the `AT_NULL` terminator. Nothing
else is advertised: a missing key is honest, a fabricated one is not.

The environment is a fixed, documented list (`ECHOS=1`, `PATH=/BIN`,
`TERM=none`) rather than an inherited one, because there is nothing yet that
could pass one in.

### User-space ABI and runtime

`include/echos/abi.h` is the single authoritative definition shared by kernel
and user code: syscall numbers, error codes, descriptor limits, the stack
window, the `AT_*` values and the size limits below. `user/include/echos/`
contains only what a user program needs (types, `unistd.h`, `runtime.h`,
`errno.h`, `string.h`); no kernel header includes anything from `user/`.

| Call | Number | Arguments | Returns |
| --- | --- | --- | --- |
| `SYS_EXIT` | 0 | `status` | does not return |
| `SYS_WRITE` | 1 | `fd`, `buffer`, `length` | bytes written, or `-E*` |
| `SYS_GETTICKS` | 2 | - | 100 Hz tick count |
| `SYS_GETPID` | 3 | - | process id |
| `SYS_OPEN` | 4 | `path`, `flags` | fd, or `-E*` |
| `SYS_READ` | 5 | `fd`, `buffer`, `length` | bytes read (0 at EOF), or `-E*` |
| `SYS_CLOSE` | 6 | `fd` | 0, or `-E*` |
| `SYS_FORK` | 7 | - | child pid in the parent, 0 in the child |
| `SYS_EXEC` | 8 | `path`, `argv` | does not return on success, else `-E*` |
| `SYS_WAIT` | 9 | `pid`, `status_out` | collected pid, or `-E*` |
| `SYS_SLEEP` | 10 | `ticks` | 0 after at least `ticks` ticks |
| `SYS_YIELD` | 11 | - | 0 |
| `SYS_PIPE` | 12 | `fds_out[2]` | 0, or `-E*` |
| `SYS_GETINFO` | 13 | `index`, `info_out` | 1, 0 at the end, or `-E*` |
| `SYS_GETPPID` | 14 | - | parent pid (0 for a kernel process) |
| `SYS_OPENDIR` | 15 | `path` | directory fd, or `-E*` |
| `SYS_READDIR` | 16 | `fd`, `entry_out` | 1, 0 at the end, or `-E*` |
| `SYS_MEMINFO` | 17 | `info_out` | 0, or `-E*` |
| `SYS_CLEAR` | 18 | - | 0 |

`int $0x80` with the arguments in `rdi`, `rsi`, `rdx` and the result in `rax`;
every wrapper in `user/runtime/syscall.S` is three instructions plus a `ret`, so
applications call functions and never write assembly.

Error codes: `EPERM 1`, `ENOENT 2`, `EIO 5`, `E2BIG 7`, `ENOEXEC 8`,
`EBADF 9`, `ECHILD 10`, `EAGAIN 11`, `ENOMEM 12`, `EFAULT 14`, `ENOTDIR 20`,
`EISDIR 21`, `EINVAL 22`, `EPIPE 32`, `ENOSYS 38`, `ENOTSUP 95`. A wrapper
returns the negative value; `unistd.h` sets `errno` from it, so both styles are
available and both are visible in the boot log.

Limits: `SYS_IO_MAX` 4096 bytes per read or write (copied through the calling
process's own bounce buffer, so a blocked call cannot corrupt another
process's data), `SYS_PATH_MAX` 128, `ECHOS_FD_MAX` 16, `PROCESS_MAX` 32.

### Syscalls, descriptors and process lifecycle

- **Dispatch** (`kernel/syscall/syscall.c`). Vector `0x80` is a DPL-3 IDT
  gate; the ISR stub hands over the same `struct interrupt_frame` as any other
  interrupt, so the dispatcher reads `rax` (number) and `rdi`/`rsi`/`rdx` and
  writes the result back to `rax`. It refuses a frame whose `cs` claims CPL 0,
  refuses an unknown number with `-ENOSYS`, and refuses every call from a thread
  with no process or no space. Before touching a user pointer it checks that the
  thread's `space` is the one loaded in CR3 - validating one page table and
  copying through another would be a way to read kernel memory - then asks
  `vmm_space_user_range()` about the whole buffer, with the length capped
  first so `base + length` cannot wrap.
- **Descriptors** (`kernel/fs/fd.c`). Each process slot holds 16 descriptors.
  `0`, `1` and `2` exist from creation: 0 is the console stream (reads block
  until a line is complete, see the console input section), 1 and 2 are the
  same serial/framebuffer sink and accept writes. `SYS_OPEN` resolves the path
  through the VFS and refuses directories (`-EISDIR`), missing paths
  (`-ENOENT`) and any flag other than `O_RDONLY` (`-ENOTSUP`: the filesystem has
  no write path at all, so "read-only file system" would overstate what
  exists). `SYS_READ` on a
  file returns short reads at the end of the data and `0` at EOF; a zero-length
  read returns `0` without touching the buffer. `SYS_CLOSE` marks the slot free
  and drops the VFS reference; closing `0`/`1`/`2` is allowed and their slot
  then behaves like any other closed one (`-EBADF`). A descriptor table belongs
  to its process slot and is cleared by `fd_table_reset()` in
  `process_release`; no call can name another process's table, because the only
  table the kernel ever looks at is `current_process->fds`.
- **Processes** (`kernel/proc/process.c`, `echos/process.h`). A static table of
  32 slots. `process_create(spec, &error, &elf)` validates the spec, resolves
  `spec->path` through the VFS, takes a free slot, creates an empty space and
  loads the image into it with `elf_load()`; then it builds the stack, resets
  the descriptor table to the three standard streams and publishes the slot.
  Anything that fails before publication destroys the space and leaves the slot
  untouched, so a refused creation is invisible to the rest of the kernel.
  `process_start()` creates a *pending* thread (`thread_create_pending`) so
  `space`, `owner` and `on_reap` are all set before the thread can run, records
  the start tick and makes it ready; `process_entry_point()` and
  `process_stack_pointer()` are what `process_user_entry()` hands to
  `enter_user_mode()`. A process is one thread: nothing in the design shares a
  space between two `struct thread`s.
- **Teardown.** `process_release()` is the only place a space is destroyed, and
  it runs from the thread's `on_reap` hook, i.e. from `reap_zombies()` on
  another thread's stack, after the dying thread's kernel stack was freed and
  after CR3 was switched away from its space. It closes the descriptor table,
  destroys the space (which frees every user frame and the page-table frames
  below the shared kernel half) and clears the slot, recording the exit status.
  `vmm_space_destroy()` repeats the CR3 check itself, because a caller that
  forgot would otherwise free the tables the CPU is standing on. The scheduler
  keeps no copy of "which space is loaded": it compares against CR3, so it
  cannot hold a stale idea and skip a needed reload. `scheduler_reap_zombies()`
  panics if a dead thread names a space but has no `on_reap` hook, so a future
  thread type cannot leak one silently.
- **A fault in ring 3 kills its process.** The exception path looks at
  `frame->cs`: a fault whose low bits say CPL 3 came from user code, and the
  kernel must not die for it. `exception_kills_process()` lists the exceptions
  ring 3 can raise itself (0, 1, 3-7, 10-14, 16, 17, 19, 21); for those the
  handler reports the register state and CR2, calls `process_note_fault()` so
  the status says "killed by a fault" rather than "exited", marks the current
  thread dead and enters `thread_exit()` - the same path as a normal
  `SYS_EXIT`. The `iretq` that would have returned to ring 3 never runs, the
  frame is abandoned on the dying thread's kernel stack, and the scheduler later
  frees that stack, the address space and the process slot from another thread.
  NMI, double fault, machine check, the virtualization and reserved vectors
  still panic even from CPL 3: they say the machine or the kernel's own stack is
  unsound, not that a process overstepped.

- **Process states and relationships** (`process.c`). Each slot carries a
  monotonically allocated PID, a parent slot index (`PROCESS_NO_PARENT` for the
  kernel's own processes), a children bitmask, a state, a start tick, an exit
  status and a fault vector. `process_transition()` enforces the legal edges
  (`CREATED -> READY -> RUNNING -> BLOCKED/READY/ZOMBIE -> REAPED`) and panics
  on anything else, so a process can never be "running and zombie". A child is
  registered in its parent's bitmask at creation. When a parent is released
  before its children, `process_release` re-parents the children to the kernel
  (dropping them from the mask) instead of leaving a dangling index; an
  unparented or orphaned process is released immediately, a parented zombie
  stays until `process_wait()` collects it. PIDs are never reused while a
  zombie still references one.
- **`fork`** (`process_fork` in `process.c`, `vmm_space_clone` in `vmm.c`)
  clones the caller's user pages eagerly into a new space and copies the
  descriptor table with the documented shared-file policy (each descriptor
  refers to the same VFS node; pipe ends are refcounted). It copies the saved
  user frame and resumes the child through `enter_user_mode_regs` with
  `rax = 0`, while the parent's syscall returns the child's PID. Every step is
  rolled back on failure: the new space, frames, thread and slot are released
  and the parent continues with `-ENOMEM`. The writable-page isolation is
  tested in both directions by FORKTEST.
- **`exec`** (`process_exec`). The replacement is validated and loaded into a
  *separate* space with a freshly built stack and `argv`; only after that does
  the kernel commit: the thread's space/entry/stack are replaced, CR3 is
  reloaded, and the old space is destroyed after the switch. A failure at any
  validation or allocation step returns `-ENOENT`/`-EISDIR`/`-ENOEXEC`/`-EINVAL`
  to the running image, which is untouched.
- **`wait`** (`process_wait`). The caller checks its own children mask; a
  finished child is collected immediately (status copied, slot released), and a
  running one makes the caller `BLOCKED` on the wait channel derived from the
  parent's slot, then `scheduler_block()`. Exit calls
  `scheduler_wake_all(parent_channel)`, so a blocked parent is scheduled again
  on the next switch. A second `wait` for the same PID finds no child and
  returns `-ECHILD`, and a PID that is not this parent's child is refused with
  the same code; the sole owner is the parent's mask, so no double collection
  is possible.
- **Pipes** (`kernel/ipc/pipe.c`). A pipe is a 1024-byte ring with reader and
  writer counts. `write` copies what fits, then blocks on the pipe channel until
  the reader drains it; `read` returns what is buffered (partial reads are
  legal) and returns `0` (EOF) only when the last writer has closed; a write to
  a pipe whose last reader closed returns `-EPIPE`. The object is freed when the
  last descriptor to either end is closed, including at process release.
- **Scheduler blocking** (`kernel/sched/scheduler.c`). A blocked thread carries
  the channel it waits on; `scheduler_block(channel)` removes it from the ready
  queue and links it in a global wait list, `scheduler_wake_all(channel)` moves
  every matching thread back to the ready queue. The idle thread keeps the CPU
  in `hlt` while every user thread is blocked, and `scheduler_blocked_count()` is
  asserted back to zero at the end of the boot. `schedule()` reaps zombies
  *before* its "nothing runnable" branch, so a parent that dies while waiting
  cannot leave a zombie unreaped.
- **Console input** (`kernel/drivers/console_input.c`, fed by `ps2.c`). IRQ1
  only enqueues ASCII, `\n` or `\b` into a raw ring; `console_input_poll()` in
  thread context drains it, echoes characters, handles backspace and line
  completion, and wakes the console channel. `read` on fd 0 copies a completed
  line (or blocks first), capped by the caller's buffer; a short buffer leaves
  the rest of the line queued, and there is no end-of-file condition. The
  driver self-test injects scancodes with console feeding disabled, so its
  synthetic `a`/`B` never becomes user input.
- **Directories** (`SYS_OPENDIR`/`SYS_READDIR`, `vfs.c`, `fat32.c`).
  `opendir` resolves a path, requires `VFS_NODE_DIR` and returns a descriptor
  with a private cursor; `readdir` copies one `struct echos_dirent` (name, type,
  size) per call, returns `0` at the end and refuses a file descriptor with
  `-ENOTDIR`. Long FAT32 names are preserved because the enumeration reuses the
  same checksum-validated LFN chain as lookup.
- **Process information** (`SYS_GETINFO`, `SYS_MEMINFO`). `getinfo(index, &out)`
  walks the live slot table in index order, skipping free slots, and fills the
  ABI struct with PID, PPID, state, exit status and name - never a pointer or a
  physical address. `-EINVAL` covers a bad index buffer; `meminfo` reports frame,
  user-frame, space, heap, process and thread counts from the real allocators.
- **User-space shell and runtime** (`user/bin/shell.c`, `user/runtime/`). The
  shell is an ordinary ELF64 program: a fixed line buffer, in-place tokenizer,
  built-ins (`help`, `clear`, `echo`, `pwd`, `ls`, `cat`, `cd`, `ps`, `mem`,
  `uptime`, `exit`) implemented over syscalls, and external commands resolved by
  turning a bare name into `$PATH/<UPPERCASE>.ELF`, forking, `exec`ing,
  `waitpid`ing and printing the real exit status. `shell -c "cmd"` runs one line
  non-interactively for the boot test; extra arguments become `argv` for the
  child. The runtime exposes `fork`, `execv`, `waitpid`, `sleep_ticks`,
  `sleep_ms`, `yield`, `pipe`, `opendir`/`readdir`, `getinfo`, `meminfo`,
  `console_clear` and the file calls, all thin `int 0x80` stubs.

Known user-mode limits: no signals, so a process learns why a child died only
from the status value; syscalls run with interrupts disabled and are not
preemptible (blocking calls voluntarily yield through the scheduler); `fork`
copies eagerly instead of copy-on-write; a process is still exactly one thread;
there is no dynamic linker or shared library; the environment is fixed; the
shell has quoting, escapes, `$NAME` expansion, input redirection and pipelines,
but no output redirection (the filesystem cannot create files), no globbing, no
command substitution, no job control and no background jobs.

### Failure handling

`panic()` disables interrupts, switches the console to a red scheme, prints
the message on both outputs and halts. The exception reporter names the ring
the fault came from (`from user mode` / `from kernel mode`), and that is what
decides the outcome: a ring-3 fault kills only the offending process (see the
user mode section), while everything else - a fault in kernel mode, NMI,
double fault, machine check - halts the machine. There is no recovery from a
kernel panic: no restart of the scheduler, no reboot, no crash dump.

## Build system

`make` drives everything. C sources and assembly sources are discovered under
`kernel/`, compiled with freestanding flags (`-ffreestanding`, `-fno-pic`,
`-fno-pie`, `-mno-red-zone`, `-mcmodel=kernel`, `-mgeneral-regs-only`,
`-nostdinc` plus only GCC's own headers) and linked `-nostdlib` with
`libgcc` for 64-bit division helpers.

`scripts/mkiso.sh` assembles the ISO tree and runs the official hybrid ISO
recipe from the Limine manual, then verifies that El Torito entries exist
before reporting success. `scripts/boot-test.sh` performs the QEMU boot test.

## Deliberate decisions

- **Higher-half kernel.** Limine's x86_64 entry contract already provides
  long mode, paging and a higher-half mapping; linking at
  `0xffffffff80000000` keeps the door open for a conventional address space
  split in Milestone 4.
- **Polled serial before interrupts.** The IDT and interrupt controllers do
  not exist yet, so polled transmit is the only honest implementation. It is
  replaced by interrupt-driven I/O once IRQ routing exists.
- **Own page tables instead of patching Limine's.** Limine's tables served the
  kernel well for three milestones, but they are the bootloader's data
  structure. Building a PML4 from scratch makes the kernel's address space
  explicit and gives each section its real permissions from the first boot.
  The switch is verified by continuing to run: console output, the HHDM-based
  boot report and timer interrupts all still work afterwards.
- **Host GCC fallback.** A cross-compiler is preferred and used automatically
  when `x86_64-elf-gcc` is present. Because the kernel is compiled
  `-ffreestanding -nostdlib` and links only `libgcc`, a host gcc targeting
  x86_64 produces the same ELF output; this keeps the project buildable on
  machines where a cross-compiler cannot be installed. `make toolchain`
  reports which compiler is in use.
- **Pin the bootloader.** Limine 12.11.2 is pinned by version and SHA-256; the
  protocol header copied into `include/limine.h` comes from the same tag so
  structures and the bootloader cannot drift apart.
- **PIC + PIT before APIC timer.** The milestone asked for the classic
  8259/PIT path, and it is the smallest honest way to get preemptive
  interrupts working. The local APIC is used only as the virtual-wire bridge
  it must be; the APIC timer and I/O APIC routing belong with SMP bring-up.
- **A bitmap for frames, not a linked list.** A bitmap over physical memory
  is simple to reason about, needs no metadata pages interleaved with RAM, and
  makes "is this frame free?" a single bit test. 64 GiB at 4 KiB per frame
  costs 2 MiB of `.bss`; the limit is explicit and reported rather than
  silently truncating larger machines.
- **Exception testing without weakening the kernel.** The fault test is
  selected by a Limine command line on a separate boot entry, so the normal
  image keeps a real panic path while the test still proves the handler runs.
- **Heap backed by the VMM, not a static pool.** Reserved `.bss` would either
  waste RAM or cap allocation size. Mapping frames on demand keeps unused heap
  free and makes the heap's pages non-executable like the rest of data.
- **ACPI tables through the device window, not the HHDM.** The RSDP lives in
  reserved low memory on BIOS, which is deliberately absent from the direct
  map; mapping the exact pages is the only path that works identically under
  both firmwares.
- **One input decoder per device, one drain loop per interrupt.** Sharing the
  i8042 output buffer means an interrupt can contain bytes for either device.
  Draining until empty and routing by the AUX status bit is more robust than
  assuming IRQ1 always means a keyboard byte.
- **Input tested by injection, not by assumption.** The drivers' decode
  self-test proves the translation logic, but only QEMU `sendkey` and
  `mouse_button` through the real PS/2 device prove that IRQ1/IRQ12, the PIC
  cascade and the IDT dispatch actually work. That is what `make test-input`
  runs.
- **Polled AHCI before an interrupt-driven block layer.** One command at a
  time and one sector per command is slow, but it is simple enough to be
  verified completely at boot. Queues, NCQ and interrupts belong with the
  scheduler, when there is something to overlap with.
- **The filesystem is tested against a real image, not a built-in blob.** The
  FAT32 volume is created by mtools, attached as an actual SATA disk, read
  through the real AHCI driver, and the file's bytes are compared with known
  text. No part of the storage path is stubbed.
- **Read-only storage first.** Writes need allocation, failure handling and a
  consistency model; a verified read path is the honest Milestone 6 target.
- **Preempt with the timer, but only after the EOI.** Polled, cooperative
  scheduling was the right first step because it needed no interrupt-frame
  work. Making the same 100 Hz tick drive round-robin costs one call after
  `pic_send_eoi()`, and it is what stops one bad thread from owning the
  machine. The EOI has to go out before the switch: the controller must be
  able to raise the next tick while the preempted thread is not scheduled.
- **Disable interrupts as the kernel lock.** With one CPU and one asynchronous
  source, a critical section is exactly the span where interrupts are off.
  `kmalloc`/`kfree`, `kprintf` and the scheduler queues all use
  `irq_save_disable()`. This is honest for the current kernel and is the
  thing that will have to become a real spinlock before SMP.
- **RFLAGS belongs to the thread.** A thread created by `thread_create()` and
  first switched in from inside the timer handler would otherwise start with
  interrupts disabled and never make progress. Saving and restoring RFLAGS in
  the context makes a thread's interrupt state its own, including across
  preemption.
- **Dead threads are reaped by somebody else.** A thread cannot free the stack
  it is still standing on, so it becomes a zombie and a later switch from a
  different stack frees it. This keeps allocation out of the switch path and
  needs no reaper thread.
- **`int 0x80`, not `syscall`/`sysret`.** The `syscall` instruction is faster,
  but it needs an MSR-based entry, a separate return path and its own handling
  of the swapped RFLAGS and RSP. A DPL-3 interrupt gate reuses everything the
  kernel already has: the ISR stub, the `struct interrupt_frame` convention,
  the TSS.RSP0 stack switch on a privilege change and the existing `iretq`
  return. The cost is a slower entry; the benefit is one frame layout for
  every kernel entry point, maintainable and testable in one place. A syscall
  path can be added later without changing the interface.
- **Syscalls are not preemptible.** The gate clears `IF` on entry, and the
  handler leaves it clear, so a syscall cannot be interrupted by the timer or
  blocked halfway through. That makes the implementation trivially correct
  today, at the cost of head-of-line latency for a slow call; the three
  current calls do bounded work (a 255-byte copy at most). Blocking calls
  (`read`, `wait`) will need either an `sti` around the blocking part or the
  `syscall` path above.
- **A flat user blob before an ELF loader.** The point of this milestone is
  the privilege transition, the address space and the syscall entry, not
  binary formats. A blob copied into one page, entered at a fixed address,
  keeps the loader's absence visible in the code instead of hiding it behind
  a half-finished parser.
- **Clone the kernel half by copying PML4 entries.** Building the kernel half
  twice would give each process its own kernel page tables, which would then
  silently diverge: a heap chunk mapped for one process would not exist for
  the next. Sharing the lower-level tables makes the kernel mapping identical
  everywhere by construction, and the invariant is documented at both ends
  (`vmm_create_space()` and `vmm.c`'s comments).
- **The user program proves isolation instead of describing it.** Both
  processes map the same virtual data page to different physical frames, and
  the kernel refuses to start them unless the translations differ. Two
  different messages from the same virtual address cannot be produced by a
  shared address space, so the boot test proves the property rather than
  trusting the code that implements it.
- **A real ELF loader instead of another blob.** A flat binary with compile-time
  addresses cannot express per-segment permissions, BSS or a program-header
  table, and a half-written parser hidden behind one would be worse than none.
  The loader validates the whole file before it maps a single page, and its
  own test suite runs 32 malformed images at every boot, so the parser is
  exercised by the boot test rather than by the demos alone.
- **Two phases, so a bad file costs nothing.** Validation never allocates, and
  loading destroys its partial space and every frame it took on any failure.
  That is what makes the leak test meaningful: 15 refused loads in a row must
  leave the frame and space counters where they started.
- **`AT_PHDR` only when it is really mapped.** Advertising the table's address
  because the ELF specification allows it would hand a static program a pointer
  that faults. The linker script puts the table inside the first `PT_LOAD`
  instead, and the loader checks the mapping before it fills the auxv entry.
- **One authoritative ABI header.** `include/echos/abi.h` is included by both
  the kernel and the user runtime, so a syscall number, an error code or the
  stack window cannot drift between the two sides. User headers are a separate
  tree; no kernel header includes anything from `user/`.
- **Descriptors belong to the process slot.** There is no global open-file
  table to get wrong: `current_process->fds` is the only table a syscall can
  reach, it is cleared on release, and `stdin` reports `-ENOTSUP` rather than
  pretending a read worked.
- **Reaping, not exiting, owns the space.** A space is destroyed only from
  `process_release` through the thread's `on_reap` hook, i.e. after the CPU has
  switched away from both the space and the stack. The alternative - freeing
  in `thread_exit` while CR3 still names the tables - is the classic way to
  triple-fault a kernel.
- **User pointers are validated, and the test proves it.** `write` checks that
  the whole buffer belongs to the caller's space before copying. The user
  program deliberately passes an unmapped pointer and exits with code 1 if the
  kernel accepts it, so an over-permissive syscall fails the boot test instead
  of quietly leaking kernel memory.

## Memory, scheduling and user state (Milestone 11)

### Physical frames and copy-on-write

Every 4 KiB frame has a one-byte reference count in `.bss`. `pmm_alloc_frame`
returns a frame with count 1, `pmm_retain_frame` increments, and
`pmm_free_frame` decrements and only returns the frame to the bitmap at zero;
a release of a frame whose count is already zero panics instead of corrupting
the allocator. `pmm_audit()` cross-checks the bitmap, the counters and the
reference table, and is called at boot after every demo.

Fork uses `vmm_space_clone_cow`: writable user leaves are shared with the
parent and marked read-only plus a software COW bit (PTE bit 9). A write fault
with the COW bit `vmm_space_resolve_cow` allocates a private frame, copies the
page, clears the marker and restores write permission. `vmm_space_protect_page`
does not copy a COW page whose frame now has a single reference; it simply
clears the marker, which is what `mprotect(PROT_WRITE)` after a child exits
needs.

### VMAs and demand paging

`struct vma_space` holds a small fixed array of regions. `mmap` only accepts
anonymous private mappings, records `VMA_ANON | VMA_LAZY`, and maps nothing;
the first access faults, `process_handle_fault` finds the region, and
`vmm_space_map_new_page` installs a zeroed frame with the region's protection.
A fault outside every region is delivered as a contained process kill, never as
a kernel panic. `munmap` removes the metadata and unmaps the covered leaves;
`mprotect` refuses to make a mapping writable that was never writable.

### Kernel access to user memory

Syscalls run with CR0.WP set, so a kernel store into a copy-on-write page would
fault in ring 0. `user_prepare_write` resolves COW pages and materialises lazy
pages (`process_handle_fault`) before `copy_to_user`, `read(2)`'s destination
and any other kernel store; `user_prepare_read` does the demand-page half for
`copy_from_user`, `exec`'s argv and `write(2)`'s source. A page the program
made read-only with `mprotect` is not silently overridden: the write is
reported as `EFAULT`.

### Heap

The heap keeps live, peak, allocation, release and failure counters as it
splits and coalesces, and can report the largest free block. A boot demo
allocates 48 blocks of pseudo-random size, verifies every byte, frees and
reallocates half at different sizes, verifies again and requires the live
counter, the list walk and the free-frame count to return to their baselines.

### Synchronization and CPU state

`kernel/sync/sync.c` provides a mutex, a spinlock, a counting semaphore, a
condition variable and wait queues. All sleepers block through
`scheduler_block`, which saves and restores the interrupt flag itself; no
primitive sleeps with interrupts disabled or spins with them enabled. The
scheduler runs a linear priority scan (0–31, default 16) with round-robin
among equals, keeps per-thread switch/slice statistics, and preserves the
existing blocking and reaping rules.

Each thread owns a 512-byte FXSAVE image. The scheduler FXSAVEs the outgoing
thread and FXRSTORs the incoming one on every real switch; CR0.TS is never
set, so there is no lazy state and no #NM path. `fpu_init` checks CPUID for
FXSR+SSE+SSE2, enables CR4.OSFXSR/OSXMMEXCPT and CR0.MP only when all three
are present, and leaves floating point disabled otherwise. AVX/XSAVE is
deliberately not enabled. `fpu_restore` checks the installed MXCSR against the
saved image and logs any mismatch.

### Shell and descriptor plumbing

The native shell parses its own lines before executing anything, with a
grammar small enough to state completely:

```text
line   := stage ('|' stage)*          at most 4 stages
stage  := word+ ('<' word)?           one input redirect per stage
word   := quoted | escaped | $NAME | plain character  (any mix, concatenated)
```

Single quotes are literal; double quotes allow `\\`, `\"`, `\$` and `$NAME`;
`\` outside quotes escapes any one character. An unset `$NAME` expands to
nothing, a `$` with no name after it stays a literal dollar sign in both kinds
of quotes, and an empty quoted word (`""`) is a real empty argument rather than
a missing one. A word or line is at most 192 bytes and a stage at most 8 words;
a line that breaks any of those limits, ends inside a quote or after a
backslash, or leaves an empty stage is refused with a message and status 2, not
truncated or partly run.

A single built-in runs in the shell process (so `cd` persists and `pwd` is
meaningful); anything with a pipe or a redirect runs in forked children, which
is what POSIX says a pipeline does anyway. Each child sets its ends with
`dup2()` and then closes every pipe descriptor it inherited, so the only
references left to a pipe end are the ones that belong to the stage using it:
end of file therefore arrives exactly when the last writer exits, and a writer
whose reader is gone gets `-EPIPE`. The parent closes its own copies only after
every stage has been forked, and if a later `fork()` fails the already-started
stages see the closed ends and fail instead of blocking, so a half-built
pipeline cannot hang the shell. The pipeline's status is its last stage's;
diagnostics from a stage go to descriptor 2, so redirecting standard output
into the next stage cannot swallow the reason a stage failed. Output
redirection is rejected with an explanation rather than accepted and ignored,
because nothing can create the target file yet.

`dup2(oldfd, newfd)` (syscall 33) installs a copy of an open descriptor at a
chosen number. It validates both numbers first, is a no-op when they are equal,
and takes the new reference *before* releasing the old destination, so a
descriptor that shares its pipe or file with the source cannot be closed out
from under it, and a refused call never closes anything. A duplicated pipe end
is one more reference to that end, never an independent pipe; a duplicated
file descriptor carries its own read position, because EchOS descriptors are
value copies rather than POSIX open-file descriptions. `fd_table_reset` still
releases every reference at process exit, so a pipeline that faults its last
stage cannot leak a pipe.

### Syscall interface

The ABI is now 34 calls (0–33): the Milestone 9 set, the Milestone 11
additions (`mmap`, `munmap`, `mprotect`, `memstats`, `uname`,
`clock_gettime`, `nanosleep`, `getpgrp`, `setpgid`, `getprio`, `setprio`,
`schedstat`, `fstat`, `stat`) and `dup2`. Return
values are `-errno`; user pointers are validated page by page; `CLOCK_REALTIME`
is refused because there is no wall clock, and the monotonic clock is the
calibrated TSC when available with PIT ticks as the fallback.

### Signals, terminal and job control (Milestone 18)

Signals are kernel-managed events with three pieces of per-process state, all
fixed-size and allocation-free: a 32-bit pending set, a 32-bit mask, and a
disposition per signal (default, ignore, or a validated ring-3 address).
Generation and delivery are deliberately separate: `kill()`, a terminal
character or a stop/continue records the bit and returns, and
`signal_deliver_pending()` runs only at a return-to-user boundary -- the end of
`syscall_dispatch()` or the return from an interrupt that interrupted ring 3.
Nothing is delivered from inside an interrupt handler, and no signal can move
the scheduler's queues.

A user handler is entered through a frame the kernel builds below the
interrupted `rsp` (restorer address, then a `struct echos_sigcontext`), and it
returns through `SYS_SIGRETURN`, which re-validates the magic, the instruction
pointer, the stack pointer and the flags before restoring anything. A frame can
never return to ring 0. The full ABI and its limits are in
`documentation/PROCESS_CONTROL.md`.

The console became a terminal: `kernel/drivers/tty.c` owns the line discipline
(canonical editing, `^C`/`^Z`/`^D`, configurable characters), the termios and
the foreground process group. IRQ1 still only queues a byte; the discipline runs
in thread context. A read from a process group that is not in the foreground
generates `SIGTTIN` and returns `-EINTR` instead of consuming input.

The process table gained `PROCESS_STOPPED` (appended, so no earlier state number
changed), a stopped thread parked on the slot's own signal channel, wait options
(`WNOHANG`, `WUNTRACED`, `WCONTINUED`) and a status encoding that keeps the
Milestone 9 contract that a normal wait status *is* the exit code. The shell
runs every non-builtin command line as a job with its own process group, so a
pipeline is stopped and continued as a unit by `^Z`, `fg` and `bg`.

## Planned subsystems

Still ahead: writable FAT32 and partition tables, a buffered C library and
development tools, a network device driver and socket layer, USB/NVMe, and full
ACPI power management. Multiprocessor scheduling is
designed for but not implemented: the scheduler has no per-CPU state. The ring 3
memory interface, copy-on-write, demand paging, sync primitives, FPU isolation,
heap diagnostics and the user-space shell exist and are tested on every boot.

Each is added as a real, compiled, tested implementation; the status
dashboard records what actually exists.
