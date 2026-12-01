# EchOS development log

Newest entries first. Every claim here corresponds to a command that was
actually run; output is quoted, not paraphrased.

---

## 2026-12-01 — Milestone 18: signals, TTY, process groups and job control

A process-control subsystem built on the existing process table, scheduler and
console rather than beside them.

### What was found

The process model already had pids, parents/children, zombies, reparenting to
the kernel, process groups and a `sid` field, but nothing acted on signals: the
`sid` was set and never changed, there was no `setsid()`, groups could not be
signalled, and the console was a single line assembler with no notion of who
owned the input. `process_wait` blocked without being interruptible, so a
process could not be reached once it was waiting.

### What was added

- **Signal state** in the process slot: `sig_pending`, `sig_blocked`,
  `sig_handler[]`, `sig_handler_mask[]`, `sig_restorer`, plus stop/continue
  reporting flags. All fixed-size; generation cannot fail halfway.
- **Generation and delivery split.** `signal_send()` records a bit, interrupts a
  blocked thread (`scheduler_interrupt_thread()`), and returns.
  `signal_deliver_pending()` runs at two boundaries only: the end of
  `syscall_dispatch()` and the return from an interrupt that interrupted ring 3.
  No handler logic runs in an interrupt context.
- **Handler frames and `SIGRETURN`.** The kernel writes the restorer address and
  a `struct echos_sigcontext` below the interrupted `rsp`; the restorer traps
  back with `SYS_SIGRETURN`, which re-validates magic, `rip`, `rsp` and rebuilds
  `rflags` from an allow-list (no IOPL/NT/VM), so a forged frame cannot climb to
  ring 0. A refused frame restores nothing.
- **Default actions** including stop and continue, with `PROCESS_STOPPED`
  appended to the state enum and a parked thread on a per-slot channel. A
  stopped process keeps its address space, descriptors and stack.
- **`EINTR` policy**: tty, pipe, `wait` and `sleep` return `-EINTR` with nothing
  consumed; nothing is auto-restarted.
- **Sessions**: `setsid()`/`getsid()`, the POSIX group-leader rule, and a
  cross-session `EPERM` for both signalling and `getsid`.
- **A terminal** (`kernel/drivers/tty.c`): canonical line discipline with
  configurable `VERASE`/`VKILL`/`VEOF`/`INTR`/`QUIT`/`SUSP`, echo control,
  bounded queues, termios, foreground process group, and `SIGTTIN` for a
  background reader. The keyboard interrupt still only queues a byte.
- **Wait options and status encoding** (`WNOHANG`, `WUNTRACED`, `WCONTINUED`,
  `WIFEXITED`-style decoders) keeping the existing "status is the exit code"
  contract for normal exits.
- **Shell job control**: a job table, one process group per command line (both
  sides call `setpgid`, closing the fork/exec race), terminal hand-over,
  `jobs`/`fg`/`bg`/`wait`, `&` with correct quoting, `WNOHANG` notification
  before each prompt, and a stopped pipeline that can be resumed.
- **Nine ring-3 tests** and two harnesses: `sigtest`, `sigmasktest`,
  `sigchildtest`, `pgrouptest`, `sessiontest`, `ttytest`, `jobtest`,
  `pipejobtest`, `signalstress`, plus `scripts/test-signals.sh`,
  `scripts/test-jobs.sh`, `scripts/shell_drive.py` and the
  `make test-signals` / `make test-jobs` targets.

### Builds actually run

```
$ make kernel
gcc -std=c17 ... -c kernel/drivers/tty.c -o build/obj/kernel/drivers/tty.o
gcc -std=c17 ... -c kernel/proc/signal.c -o build/obj/kernel/proc/signal.o
linked build/echos.elf

$ scripts/build-user.sh
built build/user/bin/SHELL.ELF (102920 bytes)
built 36 user programs in build/user/bin
```

No warnings from either. `sh -n` passes on both new scripts and the monitor
driver parses as Python.

### Not verified

`qemu-system-x86_64`, `xorriso`, `mformat` and `mcopy` are all missing in this
environment, so **no boot, no injected keystroke and no test program was run**.
Every Milestone 18 behavioural claim in this entry is a code-level claim;
the status dashboard marks each row IMPLEMENTED, UNVERIFIED.

---

## 2026-11-30 — Milestone 16: filesystem integrity and storage reliability

A focused pass over the writable-storage path, fixing the defects that can lose
or corrupt user data rather than adding features.

### Defects found and fixed

- **`O_APPEND` wrote at a stale offset.** `fd_write()` chose the append
  position from `descriptor->node.size`, a copy taken when the file was opened.
  Two descriptors opened `O_APPEND` before either wrote both saw the same size
  and wrote to the same offset; the second silently overwrote the first. Fixed
  by adding a filesystem append operation (`vfs_ops.append`, `vfs_append()`):
  FAT32 reads the authoritative size from the directory entry under its
  spinlock and performs lookup, write and metadata update as one locked
  operation. The descriptor's cached size is no longer consulted.
- **`fat32_truncate()` freed clusters before updating the directory entry.** If
  the metadata update then failed, the entry still named clusters the FAT had
  marked free, and a second file could be given them. Reordered to publish the
  new size (and first cluster, when truncating to zero) first, then detach the
  tail with an end-of-chain marker, then free it, then flush. A failure now
  leaks clusters instead of dangling a live file.
- **Volume geometry was under-validated.** `fat32_mount()` accepted a BPB whose
  total sector count or FAT area exceeded the device, whose FAT had no entry
  for the highest cluster, or whose root cluster lay outside the data region.
  All of these are now rejected, along with a cluster larger than the driver's
  static cluster buffer.
- **AHCI always emitted LBA48 commands.** `issue_command()` always wrote the
  48-bit FIS and the read/write paths hard-coded 0x25/0x35, so a drive without
  48-bit support would be sent commands it cannot execute. The driver now
  selects READ/WRITE DMA EXT (0x25/0x35) or READ/WRITE DMA (0xC8/0xCA) from the
  drive's IDENTIFY result, builds the matching FIS, and rejects addresses
  beyond 28 bits on an LBA28-only device.
- **`block_read()` did not check the read function.** A device with a NULL
  read callback (or a zero capacity) is now refused before the call.

### Tests added

- `user/bin/appendtest.c` (`APPENDTEST.ELF`): append to an empty file; two
descriptors opened before either wrote (the regression case); a multi-cluster
append; append after truncation; append after reopening; and append after a
failed write. Every check compares exact bytes, not just the size.
- `scripts/test-storage.sh` (`make test-storage`) boots the shell and runs
  `STORAGETEST.ELF` and `APPENDTEST.ELF`, failing on any `FAIL` line.
- `scripts/test-persist.sh` (`make test-persist`) writes, powers the whole QEMU
  process off, hashes the disk image, boots the same image again, verifies every
  byte, and checks the image hash did not change during the read phase.

### Verification performed

`make kernel` links with no warnings; `make user` builds 27 programs including
`APPENDTEST.ELF`. QEMU, xorriso and mtools are not installed here, so the live
storage and persistence suites could not be executed and are recorded as
UNVERIFIED, not passed.

---

## 2026-11-30 — Milestone 14: shell, pipeline and descriptor integrity audit

A fresh-eyes review of the Milestone 13 shell work, with real fixes rather than
a rewrite.

### Defects found and fixed

- **Scheduler (the important one).** A thread could sit on the ready queue while
  it was already running; re-appending it wrote `next = NULL` over its own
  queue link, orphaning every thread behind it. Those threads kept state
  `THREAD_READY` and never ran again. The 3-stage pipeline exposed it every
  time: `echo a | cat | cat` woke the shell when its first stage exited, lost
  the shell from the queue, and left three zombie children and a shell blocked
  forever in `waitpid`. Instrumentation (process/descriptor dump, wait-path
  trace, ready-queue trace) showed the shell READY on no list with
  `ready_size == 2`. `ready_append()` now removes an existing entry first and
  `schedule()` does not re-queue the thread it just picked. Two-stage pipelines
  and every earlier test had passed because the corruption needs two children
  to wake the same parent.
- **Double-quoted lone `$`.** `echo "a$ b"` dropped the `$`; unquoted `$`
  stayed literal. Both paths now share one expansion helper and keep the `$`.
- **Truncated exec arguments.** A stage with the maximum 8 words passed 7 to
  `execv`; the loop bound dropped the last one silently.
- **Swallowed pipeline diagnostics.** A failing stage printed its error to
  stdout, i.e. into the pipe, so `nosuchcommand | true` reported nothing.
  Child diagnostics now go to descriptor 2.
- **Silently truncated command paths.** An over-long absolute path was copied
  with `strlcpy` and exec'd truncated; it is now refused.
- **Relative command paths.** The header promised "an argument containing `/`
  is used as given", but only a leading `/` was treated as a path, so
  `./HELLO.ELF` became `/BIN/./HELLO.ELF`. Names containing `/` now resolve
  against the working directory.
- **Built-in exit status.** `ls` and `cd` returned 0 even when they failed;
  both now return 1.
- **`dup2` reference ordering.** The destination was released before the source
  reference was taken. Safe by construction (the source always holds a
  reference) but the wrong order to rely on; it now copies, acquires, then
  releases, and the acquire/release logic is one helper shared with
  `fd_table_clone`.
- **4 KiB kernel-stack array.** A console write built `char chunk[length + 1]`
  on an 8 KiB kernel stack. It now prints in 128-byte pieces.

### Simplification

`parse_word()` had the `$NAME` expansion written twice (quoted and unquoted,
with subtly different lone-`$` behaviour); it is now one `expand_variable()`
helper. The word scanner became straight-line branches instead of a character
that was sometimes reassigned and sometimes consumed. `print_size()` was a
one-line wrapper and is gone. `run_stages()` now says explicitly that only the
last stage decides the pipeline's status.

### Kept as it was

The built-in name list next to the dispatch chain, the static word buffers and
the 4-stage cap are deliberate: they are small, and replacing them with a
table-driven dispatcher would add indirection for no gain.

### New tests

- `scripts/boot-test.sh`: the shell edge cases run through `shell -c`, so the
  expected text cannot come from a console echo. Adjacent quoted fragments,
  empty quoted words, escaped spaces, single-quote suppression, double-quote
  expansion, literal `$`, 4-stage pipelines, and refusals for an unterminated
  quote (status 2), trailing escape (2), empty stage (2) and five stages (2).
- `user/bin/pipetest.c`: direct `dup2` checks — `dup2(fd, fd)`, negative and
  out-of-range descriptors leaving the destination open, a duplicated write end
  holding the pipe until the last close, a duplicated read end sharing the
  stream, replacing a read end (the freed reader makes the writer see EPIPE), a
  duplicated file descriptor keeping its own position, and slot reuse.
- `scripts/test-shell.sh`: 40 checks now, adding empty quoted words, adjacent
  and escaped fragments, four-stage pipelines, repeated pipelines, refusal
  messages, a failed `exec` inside a pipeline, the last stage's status, and two
  no-hang prompt checks.

### Commands run

```
make iso testdisk                 # rebuild kernel, ISO and 19-program disk
scripts/test-shell.sh             # PASS (40 checks, interactive BIOS session)
scripts/boot-test.sh bios         # PASS
scripts/boot-test.sh uefi         # PASS
```

All results are QEMU results. No physical hardware was used.

---

## 2026-11-30 — Milestone 13: a real shell grammar and dup2

The shell now tokenizes before executing: single and double quotes, backslash
escapes, `$NAME` expansion from the environment, up to four pipeline stages
joined by unquoted `|`, input redirection with `<`, and an eight-line command
history (`history`). A single built-in still runs in the shell process so `cd`
persists; pipeline and redirected stages run in forked children. Output
redirection is refused with a message because no writable filesystem exists —
it is not silently accepted.

`dup2(oldfd, newfd)` was added as syscall 33 (34 calls total), with the same
reference rules as `fork`: shared pipe ends gain a reference and the old
destination is closed first. The shell connects pipes with it; close and exit
still release every reference.

### Bugs found while testing

- The first pipeline run exposed that the shell never printed an external
  command's exit status after the rewrite. Status reporting is now explicit for
  external and pipeline stages and suppressed for a single built-in.
- The test driver had no QEMU key names for `"`, `$`, `|`, `<` or `:`, so the
  new syntax could not be typed until the mapping was extended; that is a test
  harness fix, not a kernel one.

### Commands run

```
make iso testdisk                 # rebuild kernel, ISO and 19-program disk
scripts/test-shell.sh             # PASS (interactive BIOS session)
scripts/boot-test.sh bios         # PASS
scripts/boot-test.sh uefi         # PASS
```

All results are QEMU-only; no physical hardware was available. Writable FAT32,
networking/sockets, page cache, USB, NVMe and SMP remain unimplemented and are
listed as blockers rather than approximated.

---

## 2026-11-29 (latest) — Milestone 11: memory, CPU state and process infrastructure

Physical frames now carry reference counts and a double release panics.
`fork` shares writable pages copy-on-write, anonymous `mmap` regions fault in
lazily, and ring 3 can `mmap`/`munmap`/`mprotect` and read allocator and
address-space statistics. The scheduler gained priorities, per-thread FXSAVE
state keeps x87/SSE registers private, and mutex/spinlock/semaphore/condvar/
wait-queue primitives are exercised by kernel threads. Syscalls 19–32 and the
user wrappers were added; `MMAPTEST.ELF`, `FPUTEST.ELF` and the malformed-call
test `BADCALL.ELF` are new native programs.

### Bugs found and fixed by the tests

- The kernel's own `read(2)` store into a forked child's static buffer hit a
  copy-on-write page and page-faulted in ring 0. User copies now privatise COW
  pages and materialise lazy ones first (`user_prepare_write/read`), and a
  store into a page the program explicitly made read-only returns `EFAULT`.
- A forked child's thread was registered under the parent's name buffer, so
  its exit log could name an unrelated process. It now copies the name into
  the child's own slot.
- `FPUTEST` compared the whole MXCSR word, so the sticky precision-exception
  flag set by ordinary arithmetic was mistaken for a lost rounding mode; the
  test now compares the control field, and the kernel verifies FXSAVE images.
- The COW leak check took its baseline after the address spaces existed, so
  the two PML4 frames freed at teardown looked like a leak. The baseline now
  precedes creation and the accounting is exact.
- `mmap` with a length near `SIZE_MAX` was rejected as `ENOMEM` after the
  window search failed; a length larger than the entire user mapping window is
  now refused as `EINVAL` up front. `BADCALL.ELF` pins that distinction.

### Commands run

```
make iso testdisk                 # kernel + 18 user programs
scripts/boot-test.sh bios         # PASS
scripts/boot-test.sh uefi         # PASS
scripts/test-exceptions.sh        # PASS
scripts/test-input.sh             # PASS
scripts/test-shell.sh             # PASS
```

Every result above is QEMU-only; no physical hardware was available.

### Not implemented

No NIC driver exists, so no sockets or networking stack were fabricated; no
writable FAT32, page cache, USB, NVMe or ACPI power management. `mmap` accepts
anonymous private mappings only and refuses file-backed/shared mappings with
`ENOTSUP`. AVX/XSAVE is deliberately unsupported.

---

## 2026-11-29 — Milestone 9: process lifecycle, IPC and a real shell

A process is now a lifecycle object, not a one-shot ELF launch. The kernel
keeps a 32-slot table of PIDs, parent indices, children masks and enforced
states; `fork` clones a user address space eagerly, `exec` replaces an image
transactionally, `waitpid` blocks on a scheduler wait channel and collects the
child's real status, pipes carry bytes between processes with blocking on both
ends, PS/2 scancodes reach a blocked user `read`, directories can be enumerated
from ring 3, and `SHELL.ELF` - an ordinary ELF64 program - runs built-ins and
launches other ELF files with `fork` + `exec` + `waitpid`.

### What was built

- `include/echos/abi.h` - syscalls 0-18: `exit`, `write`, `getticks`,
  `getpid`, `open`, `read`, `close`, `fork`, `exec`, `wait`, `sleep`, `yield`,
  `pipe`, `getinfo`, `getppid`, `opendir`, `readdir`, `meminfo`, `clear`;
  `SYS_IO_MAX`/`SYS_WRITE_MAX`/`SYS_READ_MAX` 4096; `struct echos_procinfo`,
  `struct echos_dirent`, `struct echos_meminfo`; pipe and wait error codes.
- `kernel/proc/process.c` + `process.h` - the process table, monotonic PIDs,
  parent slot index (`PROCESS_NO_PARENT`), children bitmask, the state machine
  (`CREATED`, `READY`, `RUNNING`, `BLOCKED`, `ZOMBIE`, `REAPED`) with a panic on
  an illegal edge, fork (`process_fork`), transactional exec
  (`process_exec`), blocking wait (`process_wait`), exit/zombie/reparenting
  paths, per-process `io_buffer[SYS_IO_MAX]`, and `process_release()` as the
  only space destroyer.
- `kernel/mm/vmm.c` - `vmm_space_clone()` copies each user page eagerly,
  refusing to clone a space that has no user pages, with full rollback.
- `kernel/sched/scheduler.c` - wait channels (`scheduler_block`,
  `scheduler_wake_all`), `scheduler_blocked_count()`, wake-on-exit, and
  reap-before-idle ordering so a parent dying while blocked cannot strand a
  zombie. `thread.c` gains the per-thread wait channel.
- `kernel/ipc/pipe.c` - 1024-byte ring, read/write refcounts, EOF when the last
  writer closes, `-EPIPE` when the last reader is gone, blocking and partial
  transfers, freed with the last descriptor.
- `kernel/fs/fd.c` - descriptor table cloning for fork (own slots and offsets,
  refcounted pipe endpoints), preservation across exec, pipe endpoints,
  directory descriptors and `fd_total_open_files()`.
- `kernel/drivers/console_input.c` (new) and `ps2.c` - IRQ1 only enqueues raw
  bytes; `console_input_poll()` assembles and echoes a line in thread context
  and wakes the console channel; the PS/2 self-test feeds scancodes with
  console input disabled.
- `kernel/fs/vfs.c`, `kernel/fs/fat32.c` - `vfs_readdir()`/`fat32_readdir()`
  over the existing long-file-name chain; `opendir`/`readdir` in the syscall
  layer.
- `kernel/syscall/syscall.c` - all 19 calls, each validating the number, the
  descriptor, the user pointer/length and the CR3/space agreement before
  copying; read and write now use the caller's own bounce buffer instead of a
  global one.
- `user/` - runtime gains `fork`, `execv`, `waitpid`, `sleep_ticks`, `sleep_ms`,
  `yield`, `pipe`, `opendir`/`readdir`, `getinfo`, `meminfo`, `console_clear`,
  and bounded `printf`; 16 programs: SHELL, FORKTEST, EXECTEST, WAITTEST,
  PIPETEST, INPUTTEST, SLEEPTEST, PROCESSTEST, DIRTEST, ORPHANTEST plus the
  Milestone 8 six.
- `kernel/main.c` - lifecycle demos, the directory demo, three churn rounds,
  `run_shell_command()` (13 commands) and `interactive_shell()` (selected by
  `echos.shell=1`), with M9 assertions before the final leak check.
- `scripts/test-shell.sh` + `boot/limine.conf` entry 5 + `make test-shell` -
  QEMU monitor keystrokes drive the interactive shell and INPUTTEST.
- `tests/expected/{bios,uefi}.txt`, `scripts/boot-test.sh` - the new ordered
  expectations: 89 processes, 83 exits, 55 code-0 exits, 6 contained faults,
  13 printed refusals with per-code checks, 3 churn rounds and every counter at
  baseline.

### Bugs found and fixed (each reproduced before the fix)

1. **Pipe write larger than 255 bytes returned `EINVAL`.** `sys_write` still
   used the old "console only" cap. Fixed by using `SYS_IO_MAX` for pipes and
   files and the per-process bounce buffer; PIPETEST's 2000-byte transfer now
   passes.
2. **The PS/2 self-test's synthetic scancodes became user input.** The first
   interactive command arrived as `/BIN/ABHELP.ELF`. Fixed with a
   `feed_console` flag in `ps2.c` around `ps2_self_test()`.
3. **A blocked console reader could keep a stale completed line.** Starting a
   new line while `line_ready` was set left the old length in place. Fixed by
   resetting `line_length` when a new line starts.
4. **Scheduler zombie-reap deadlock / illegal transition.** A parent that
   exited while blocked on `waitpid` could leave its zombie unreaped, and
   `process_wait()` attempted `RUNNING -> RUNNING`. Fixed by reaping zombies
   before the "nothing runnable" branch and by transitioning the waiter
   through `BLOCKED`/`READY` explicitly.

### Verification actually run

```
export ECHOS_TOOLS=/tmp/echos-toolroot
make iso testdisk
scripts/boot-test.sh bios      # PASS
scripts/boot-test.sh uefi      # PASS
scripts/test-exceptions.sh     # PASS (vector 14 page fault, clean panic)
scripts/test-input.sh          # PASS (IRQ1/IRQ12 events observed)
scripts/test-shell.sh          # PASS (interactive session, status 0)
```

Quoted from `build/serial-bios.log`:

```
Scheduler : 92 threads created, 92 reaped, 0 ready after the lifecycle tests
Lifecycle : 3 churn rounds, 27 processes, 0 leaked spaces, frames, pipes, descriptors or heap
Syscalls  : 83 exit, 9 open, 150 read, 50 close, 38 getpid, 28 rejected, 3253 write, 4266 total, 456 getticks
User test : 89 processes created, 83 reaped cleanly, 6 killed by their own fault, 29 refused
User test : same virtual page in every space, separate frames, heap back to 192 bytes, 0 spaces, 0 frames, 0 open fds, 0 pipes, 0 blocked threads
```

and from `build/serial-shell.log`, after the monitor typed the commands:

```
echos:/BIN> ps
  PID  PPID  STATE    NAME
INPUTTEST: first line "hello" (5 bytes)
INPUTTEST: two lines received through the console input path
shell: /BIN/NOSUCHCOMMAND.ELF: cannot execute (2)
shell: process 92 exited 127
Shell      : session ended, exit status 0
```

Scheduler observations from the same boot: the two ring-3 spinners ran for 23
and 31 ticks on a 10-tick slice, the kernel's simple sleeper requested 40 ms and woke after 4 ticks (the second after 5), and WAITTEST's
blocking `waitpid` returned after the child had run 12 ticks. These are observed
counts, not estimates; the timer is 100 Hz, so 1 tick = 10 ms.

### Not done, therefore not claimed

- QEMU only (SeaBIOS and OVMF); no physical hardware was booted.
- `fork` is eager; no copy-on-write, no shared memory, no message queues.
- No signals, no user threads, no job control, no shell redirection or
  quoting, no writable filesystem, no partitions.
- The scheduler is still round-robin with no priorities or CPU accounting, and
  the kernel is single-CPU.

---

## 2026-11-29 (later) — Milestone 8: real ELF64 applications

The flat-binary ring 3 path is gone. An EchOS process now starts from a static
ELF64 file on the FAT32 volume, resolved through the VFS: the loader validates
it, maps its `PT_LOAD` segments into a fresh address space with per-segment
permissions, builds an initial stack with `argc`/`argv`/`envp`/`auxv`, enters
`e_entry` in ring 3, serves seven syscalls through per-process descriptor
tables, and reclaims everything when the process exits or faults. Six
applications are compiled from ordinary C and run at every boot.

### What was built

- `include/echos/abi.h` — the single authoritative user/kernel contract
  (syscall numbers 0-6, error codes, `ECHOS_FD_MAX 16`, `SYS_WRITE_MAX 255`,
  `SYS_READ_MAX 4096`, `SYS_PATH_MAX 128`, the `AT_*` values, the stack window
  `USER_STACK_BASE..USER_STACK_TOP` with `USER_STACK_HEADROOM`, and the load
  window `0x400000..0x40000000`).
- `kernel/proc/elf.c` + `kernel/include/echos/elf.h` — a two-phase loader over
  a callback `struct elf_source`. `elf_validate()` checks the ident, class,
  endianness, version, machine, type, header sizes, phdr count and bounds,
  `PT_INTERP`/`PT_DYNAMIC`, and each `PT_LOAD`'s sizes, file range, address
  range, alignment, overflow and flags before a single page is mapped.
  `elf_load()` maps pages, copies file bytes through the HHDM, zeroes BSS, and
  destroys the partial space on any failure. No page may end up writable and
  executable, whether a single segment asks for it or two segments sharing a
  page add up to it.
- `kernel/proc/elf_test.c` — 32 malformed images and 3 valid layouts, run at
  every boot, each compared against a frame and space baseline.
- `kernel/fs/fd.c` + `fd.h` — a 16-entry descriptor table in the process slot:
  `0` console (its read is `-ENOTSUP`), `1`/`2` the serial and framebuffer
  sink, `open`/`read`/`close` over VFS nodes with `-EBADF`, `-ENOENT`,
  `-EISDIR`, `-ENOTSUP` reported instead of fake success.
- `kernel/proc/process.c` — path-based creation, the stack builder, and
  `process_release()` as the only place an address space is destroyed (called
  from the thread's `on_reap` hook, after CR3 and the dying stack are gone).
- `kernel/syscall/syscall.c` — `exit`, `write`, `getticks`, `getpid`, `open`,
  `read`, `close`, with the syscall number, the argument ranges, every user
  pointer (via `vmm_space_user_range`) and the CR3/space agreement checked
  before any byte is copied.
- `user/` — a separate user-space tree: own headers, `crt0.S`, three-instruction
  syscall stubs, `print`/`print_uint`/`print_int`/`print_line`, a small string
  library, and a linker script that puts the program headers inside the first
  `PT_LOAD` so `AT_PHDR` is always mapped. `scripts/build-user.sh` builds and
  `readelf`-validates six images: HELLO, FILETEST, ARGVTEST, FAULTTEST,
  PROCESS, SPINNER.
- `scripts/mk-testdisk.sh` — puts the six programs in `/BIN` and adds three
  malformed fixtures (`NOTELF.TXT`, a 32-byte `BADTRUNC.ELF`, and a
  `BADSEG.ELF` whose last file-backed `PT_LOAD` points past the end of the
  file), all reproducible from the build.
- `kernel/fs/fat32.c` — long file names, because `FAULTTEST.ELF` does not fit
  8.3 and mtools stores it as `FAULTT~1.ELF`.
- `kernel/main.c` — the boot demo suite: five named applications, a two-process
  isolation pair, five loader refusals, and a churn loop of 10 loads, 5 faults
  and 15 refused creations, followed by exact counter assertions.
- `scripts/boot-test.sh`, `tests/expected/{bios,uefi}.txt`, `Makefile`
  (`make user`, `testdisk` depends on it), README, ARCHITECTURE, STATUS.

### Decisions worth recording

- **Validate everything before mapping anything.** A malformed file then costs
  no frames and no page tables, which is what makes 15 refusals in a row
  provable with a counter comparison rather than an argument.
- **`AT_PHDR` only when the table is really mapped.** The kernel looks the
  address up in the loaded page tables before filling the auxv entry; the
  linker script makes it true for our programs, and a hand-made ELF that puts
  its headers elsewhere simply gets no `AT_PHDR` instead of a faulting pointer.
- **The stack is a 16 KiB window with a fixed 12 KiB budget for startup.** The
  builder may use at most `USER_STACK_HEADROOM` (12 KiB) of it, so at least one
  page is always left for the program, and nothing is mapped below
  `USER_STACK_BASE`: overflowing the stack is a fault in the process's own
  space, not a silent walk into whatever the kernel mapped next.
- **Descriptors live in the process slot.** There is no global file table, so
  no syscall can name another process's entry; `fd_table_reset()` runs in
  `process_release()`, and closing a descriptor twice is `-EBADF`.
- **The exit status is recorded, not returned.** `process_release()` stores the
  status the thread set, so the demos can assert `exited with status 7` for
  PROCESS.ELF - the kernel does not print a status it chose.

### Bugs found during bring-up (and fixed)

1. The loader self-test expected `ELF_ERR_SOURCE` from `elf_validate()` when a
   source claimed more bytes than it held. Validation does not read segment
   data, so it cannot know; the test was wrong, not the loader. It now inflates
   a segment's `p_filesz` into the missing region and expects the error from
   `elf_load()`, which is where a corrupt cluster chain actually fails.
2. `wait_for_threads()` returned as soon as `thread_live_count()` dropped to 1,
   which happens when the thread calls `thread_exit()`, not when its zombie is
   reaped. The process slot was therefore still occupied when the demo checked
   it (`user: a finished process was not reaped`). It now calls
   `scheduler_reap_all()` before the checks, from the idle thread, where
   neither the dying space nor its stack is in use.
3. FAT32 long-name checksums were read from byte 12 (`reserved`, the NTRes
   field) instead of byte 13, so every chain was rejected and
   `/BIN/FAULTTEST.ELF` was "no such file".
4. `lfn_complete()` required the sequence counter to still be 1 after the part
   numbered 1 had been stored; it must be 0. Both LFN bugs were invisible until
   a file needed a long name - the whole demo suite reached five processes
   before the first one did.
5. `/BIN/NOTELF.TXT` was 46 bytes, shorter than an ELF64 header, so the loader
   rejected it as `truncated header` while the demo expected `bad magic`. The
   fixture is now longer than a header, so only the magic check can reject it.

### Verified

`make test`, all five suites:

```text
PASS: bios boot test (serial log: build/serial-bios.log)
PASS: uefi boot test (serial log: build/serial-uefi.log)
PASS: page-fault handler reported and panicked cleanly (log: build/serial-exceptions.log)
PASS: unexpected vector 48 reported and panicked, not swallowed (log: build/serial-unexpected-vector.log)
PASS: PS/2 keyboard and mouse events arrived on IRQ1/IRQ12 (log: build/serial-input.log)
```

The load/run/fault/reap/destroy loop, from `build/serial-bios.log`:

```text
Churn       : 10 loads, 5 faults, 15 refused loads; heap 176, spaces 0, frames 0, live processes 0, threads 1, open fds 0
Scheduler : 25 threads created, 25 reaped, 0 ready after the user tests
Syscalls    : 16 exit, 7 open, 2 read, 1 close, 7 getpid, 4 rejected, 191 write, 494 total, 266 getticks
User test   : 22 processes created, 16 reaped cleanly, 6 killed by their own fault, 20 refused
User test   : same virtual page in every space, separate frames, heap back to 176 bytes, 0 spaces, 0 frames, 0 open fds
```

Those numbers are asserted, not printed for show: the kernel panics if the heap
is not back to its pre-process value or if any space, frame, process slot or
descriptor is still owned after the churn loop, and `scripts/boot-test.sh`
requires the line verbatim in both firmware logs.

### Not done, therefore not claimed

- No physical hardware: every boot claim here is a QEMU claim (SeaBIOS and
  OVMF 2024.02), not a compatibility statement.
- No `fork`/`exec`, no `wait`, no IPC: processes are created by the kernel demo
  and reaped by the scheduler. A user program cannot start another one.
- No console input: `read` on descriptor 0 is `-ENOTSUP`.
- No dynamic linking, PIE, TLS or shared libraries: static `ET_EXEC` only.
- Syscalls still run with interrupts disabled, so they neither block nor get
  preempted.

### Next

IPC and a `wait`/exit-status interface, a console read path and descriptor
inheritance, then a small C library and a shell.

---

## 2026-11-29 — Milestone 7: a ring 3 fault kills only its process

A fault raised by ring 3 code no longer takes the machine down: the process
that caused it is killed and reaped like a normal exit, and the kernel keeps
running. The same pass reviewed the ring 3, address-space and syscall code and
fixed the things the review turned up.

### Fault containment

- `kernel/interrupts/idt.c`: `handle_exception()` now looks at `frame->cs`.
  For a fault whose low bits say CPL 3, and whose vector is one ring 3 can
  raise by itself (`exception_kills_process()`: 0, 1, 3-7, 10-14, 16, 17, 19,
  21), it reports the register state and CR2 as before, counts the fault,
  prints `User fault  : thread "..." killed by <name> at rip ..., kernel
  continuing`, and enters `thread_exit()` instead of `panic()`. The `iretq`
  that would have returned to the faulting instruction never runs, so the
  abandoned interrupt frame on the dying thread's kernel stack is harmless;
  the scheduler later frees that stack and the address space from another
  thread, exactly as for `SYS_EXIT`.
- NMI, double fault, machine check, the virtualization and the reserved
  vectors still panic even from CPL 3: they mean the machine or the kernel's
  own stack is unsound, not that a process overstepped. A fault taken in
  kernel mode still panics too.
- `echos/idt.h`: `user_fault_count()`, so `kmain` can assert that exactly one
  fault was contained rather than trusting the log.
- `kernel/user/user_fault.S` + `process_create_faulting()`: a second built-in
  program, in its own address space at the same virtual addresses. It spins
  for 5 ticks in ring 3 (so it has already been preempted and resumed), writes
  its own message page, then loads from `0x1000` - mapped nowhere. The write
  after the faulting load is a tripwire: if the kernel ever survived a ring 3
  fault by resuming at the next instruction, this process would print twice
  and the syscall-count assertion would fail.
- `kernel/main.c`: the demo now runs three processes (two normal, one
  faulting), checks the data page frames are *pairwise* distinct, and asserts
  `3 write, 2 exit, 2 rejected` plus `user_fault_count() == 1`.
- `tests/expected/{bios,uefi}.txt`, `scripts/boot-test.sh`: `Process 3`,
  `process C private page`, the `EXCEPTION 14` report, `User fault  : thread
  "user-c" killed by Page fault at rip 0x...400043`, exactly one such line,
  and `User fault` before `Scheduler : user threads finished`.

### Tightened by the review

- `vmm_space_destroy()` now refuses to free the tables CR3 is standing on: it
  switches to the kernel space first if the space is the loaded one. The
  scheduler already did this, but a caller that forgot would resume on freed
  memory and triple-fault.
- `kernel/sched/scheduler.c`: the `active_space` copy is gone. `schedule()`
  compares `next->space` against `vmm_current_space()` (i.e. CR3 itself), so
  the scheduler cannot hold a stale idea of which space is loaded and skip a
  reload. One less piece of state that can drift from the hardware.
- `vmm_space_map_page()` refuses to overwrite an already-present leaf (the
  frame that was there would leak) and invalidates the page when the space it
  is adding to is the loaded one.
- `space_leaf_entry()` reports a huge entry at an upper level as unmapped
  instead of handing it back to `vmm_space_translate()`, which would have
  applied a 2 MiB mask to what might be a 1 GiB leaf. User spaces are built
  from 4 KiB pages only, so such an entry cannot be translated correctly.
- `kernel/syscall/syscall.c`: the dispatcher panics if a `0x80` frame claims
  CPL 0 (the kernel never calls itself through the user ABI), and `sys_write()`
  refuses unless the space it validated the pointer against is the one in CR3.
  Validating one table and copying through another would be a way to read
  kernel memory; the invariant is now checked instead of assumed.
- `process_start()` destroys the freshly built space when thread creation
  fails, instead of leaking it (nothing would ever reap a process with no
  thread).

### Verified output

```text
PASS: bios boot test (serial log: build/serial-bios.log)
PASS: uefi boot test (serial log: build/serial-uefi.log)
RESULT: both firmware paths booted EchOS
PASS: page-fault handler reported and panicked cleanly (log: build/serial-exceptions.log)
PASS: unexpected vector 48 reported and panicked, not swallowed (log: build/serial-unexpected-vector.log)
PASS: PS/2 keyboard and mouse events arrived on IRQ1/IRQ12 (log: build/serial-input.log)
```

`make test` exits 0 with 183 `ok` lines (was 169). The new user-mode
assertions, from the BIOS run (UEFI reported the same lines, with 30 and 33
ticks):

```text
  ok    one ring 3 page fault, contained to its process
  ok    'User fault  : thread "user-c"' before 'Scheduler : user threads finished'
  ok    syscall rejected 2 unmapped user pointers
  ok    both user processes exited with code 0
  ok    ticks user-a ran in ring 3 = 31 (>= 10)
  ok    ticks user-b ran in ring 3 = 34 (>= 10)
```

BIOS user-mode transcript (`build/serial-bios.log`, CRLF trimmed):

```text
User mode   : ring 3 entry 0x0000000000400000, stack top 0x0000000000800000, int 0x80 (DPL 3)
Process 1   : CR3 0x0000000000121000, 0x0000000000600000 -> frame 0x0000000000126000
Process 2   : CR3 0x0000000000129000, 0x0000000000600000 -> frame 0x000000000012e000
Process 3   : CR3 0x0000000000131000, 0x0000000000600000 -> frame 0x0000000000136000
process C private page

EXCEPTION 14: Page fault
  error=0x0000000000000004 rip=0x0000000000400043 cs=0x0000000000000023 rflags=0x0000000000000246 rsp=0x0000000000800000
  from user mode
  cr2=0x0000000000001000 (faulting address)
  page not present, user mode
User fault  : thread "user-c" killed by Page fault at rip 0x0000000000400043, kernel continuing
process A private page
Syscall     : thread "user-a" passed a bad write (buffer 0x0000000000001000, 8 bytes)
User exit   : thread "user-a" exited with code 0 after 31 ticks
process B private page
Syscall     : thread "user-b" passed a bad write (buffer 0x0000000000001000, 8 bytes)
User exit   : thread "user-b" exited with code 0 after 34 ticks
Scheduler : user threads finished, 6 created, 6 reaped, 0 ready
Syscalls    : 3 write, 2 exit, 2 rejected, 785 getticks
User test   : 3 spaces, same virtual page, separate frames, 1 fault contained, all frames returned
Kernel idle: scheduler complete, timer running.
```

The fault report is the strongest evidence that the containment is real: the
fault arrived with `cs=0x23`, `rsp` on the user stack, `error=0x4` (user mode,
page not present) and `cr2=0x1000`. `process A private page` and `process B
private page` appear *after* the kill, on different CR3s, and both processes
then exit with code 0 - the fault touched one thread, its stack, its space and
its process slot, and nothing else. `6 created, 6 reaped` and `User test : 3
spaces ... all frames returned` show the killed process was reclaimed like any
other: the kernel panics unless `vmm_user_space_count()` and
`vmm_user_frame_count()` are zero and the heap is back to its baseline.

### Not done, therefore not claimed

- A killed process cannot be told why it died: no signals, no exit status, no
  parent to observe it. The kernel's log line is the only record.
- A fault in *kernel* mode still panics, which is deliberate: there is no way
  to restart the scheduler or recover a kernel stack from there.
- Syscalls still run with interrupts disabled, so they are neither preemptible
  nor blocking; there is no `read`, `wait`, `fork` or IPC.
- Still QEMU only; no physical hardware was available.

---

## 2026-11-29 — Milestone 7: ring 3, per-process address spaces, syscalls

Milestone 7 is finished: a process now runs in ring 3 in an address space of
its own and enters the kernel through `int 0x80`. The scheduler, the GDT user
segments and the TSS were used as they were — no scheduler rewrite, no second
GDT.

### Implemented

- `kernel/mm/vmm.c` + `echos/vmm.h`: a space API next to the existing kernel
  mapping code. `vmm_create_space()` allocates a PML4 and copies kernel
  entries 256-511 (sharing the lower tables), `vmm_space_map_page()`,
  `vmm_space_translate()`, `vmm_space_user_range()`, `vmm_space_destroy()`,
  `vmm_switch_space()`, plus counters for live spaces and user frames.
- `kernel/include/echos/gdt.h`, `kernel/arch/x86_64/gdt.c`: the user selector
  constants and `tss_reset_kernel_stack()`, which puts RSP0 back on the boot
  privilege stack for the idle thread.
- `kernel/sched/thread.c`, `echos/thread.h`: `space`, `owner` and `on_reap` on
  the thread. Creation is split into `thread_create_pending()` and
  `thread_start()` so those fields are set before the thread can be scheduled.
- `kernel/sched/scheduler.c`: `schedule()` switches CR3 and TSS.RSP0 to the
  incoming thread after `reap_zombies()` and before `context_switch()`;
  `reap_zombies()` destroys the dead thread's space (switching off it first if
  it is loaded) and then runs its `on_reap` hook.
- `kernel/syscall/syscall.c`, `echos/syscall.h`: the DPL-3 gate on vector
  `0x80`, dispatch for `SYS_EXIT`/`SYS_WRITE`/`SYS_GETTICKS`, user-pointer
  validation against the caller's space, and counters.
- `kernel/proc/process.c`, `kernel/proc/entry.S`, `echos/process.h`: the
  process table, the page layout (`0x400000` code, `0x600000` data, stack
  below `0x800000`) and `enter_user_mode()`, which builds the `iretq` frame.
- `kernel/user/user_prog.S`: the built-in user program - a flat blob copied
  into a code page, not an ELF image.
- `kernel/interrupts/idt.c`: the gate plus `from user mode` / `from kernel
  mode` in the exception report.
- `kernel/main.c`: `user_mode_demo()` - two processes that map the *same*
  virtual data page to *different* frames, verified with
  `vmm_space_translate()` before either starts - and assertions on the syscall
  counters, the heap baseline and `vmm_user_space_count()`/`vmm_user_frame_count()`
  being back to zero afterwards.
- `scripts/boot-test.sh`: `process A/B private page` ordering, exactly two
  refused pointers, exactly two clean exits, no `exited with code 1`, and at
  least 10 ticks of ring-3 runtime per process.

### Verified output

```text
PASS: bios boot test (serial log: build/serial-bios.log)
PASS: uefi boot test (serial log: build/serial-uefi.log)
RESULT: both firmware paths booted EchOS
PASS: page-fault handler reported and panicked cleanly (log: build/serial-exceptions.log)
PASS: unexpected vector 48 reported and panicked, not swallowed (log: build/serial-unexpected-vector.log)
PASS: PS/2 keyboard and mouse events arrived on IRQ1/IRQ12 (log: build/serial-input.log)
```

New user-mode assertions, from `make test`:

```text
  ok    syscall rejected 2 unmapped user pointers
  ok    both user processes exited with code 0
  ok    ticks user-a ran in ring 3 = 23 (>= 10)
  ok    ticks user-b ran in ring 3 = 32 (>= 10)
```

BIOS user-mode transcript (`build/serial-bios.log`, CRLF trimmed):

```text
Scheduler : thread stacks reclaimed, heap back to 176 bytes
User mode   : ring 3 entry 0x0000000000400000, stack top 0x0000000000800000, int 0x80 (DPL 3)
Process 1   : CR3 0x0000000000121000, 0x0000000000600000 -> frame 0x0000000000126000
Process 2   : CR3 0x0000000000129000, 0x0000000000600000 -> frame 0x000000000012e000
process A private page
Syscall     : thread "user-a" passed a bad write (buffer 0x0000000000001000, 8 bytes)
User exit   : thread "user-a" exited with code 0 after 23 ticks
process B private page
Syscall     : thread "user-b" passed a bad write (buffer 0x0000000000001000, 8 bytes)
User exit   : thread "user-b" exited with code 0 after 32 ticks
Scheduler : user threads finished, 5 created, 5 reaped, 0 ready
Syscalls    : 2 write, 2 exit, 2 rejected, 838 getticks
User test   : 2 spaces, same virtual page, separate frames, all frames returned
Kernel idle: scheduler complete, timer running.
```

The two CR3 values differ and `0x600000` resolves to a different frame in
each, which is what makes `process A/B private page` meaningful: the same
virtual address printed two different strings, from ring 3. The kernel
asserts the frames really differ before starting either process, so the demo
cannot pass with a shared space.

The `23` and `32` ticks are the reason the user program spins on `getticks`
before writing anything: the slice is 10 ticks, so a process that printed
immediately would finish without the timer ever interrupting it at CPL 3.
With the spin, IRQ0 is taken in ring 3 on the thread's own kernel stack, the
scheduler runs the other process (a different CR3) and the first one resumes
at the interrupted instruction. `heap back to 176 bytes` is the same reaping
assertion as before; the control block grew from 144 to 176 bytes when
`space`, `owner` and `on_reap` were added, and the assertion compares against
a captured baseline rather than a constant.

Syscalls come in three kinds per process: the accepted `write`, the refused
`write` at `0x1000` and `exit`. The refused one is deliberate - the kernel
returns -1 and the program exits with code 1 if it sees anything else, so
the boot test fails loudly if the pointer check ever weakens.

### Notes from bring-up

- The ring-3 transition worked on the first boot on both firmwares: no #GP,
  no triple fault, no adjustment to the `iretq` frame. The only panic during
  bring-up was the syscall-count assertion in `kmain`, which required one
  refused pointer while *each* of the two processes refuses one (`2 rejected`).
  The assertion was wrong, not the kernel; it now requires exactly two.
- The first version of the demo did not spin, so the boot log proved the
  privilege change and the address space but not that the timer could
  preempt a thread in ring 3. That is the most delicate interaction in the
  whole design (RSP0, CR3 and the return frame all have to agree), so the
  program was changed to stay in ring 3 for 20+ ticks and the test now
  requires it.

### Not done, therefore not claimed

- A fault in ring 3 panics the kernel; there is no per-process fault handling
  (superseded by the entry above: a ring 3 fault now kills only its process).
- Syscalls run with interrupts disabled, so they are neither preemptible nor
  blocking. `write` ignores its `fd` and prints on COM1; there is no `read`,
  no `wait`, no `fork` and no IPC.
- The user program is a flat blob at fixed addresses. No ELF loader, no
  arguments, no environment, one thread per process.
- Still QEMU only; no physical hardware was available.

---

## 2026-11-29 — Milestone 7: preemption, blocking sleep and thread reaping

Milestone 7's cooperative scheduler is now a preemptive one. The previous
state switched threads only when a thread asked for it, which meant one thread
that never yielded owned the machine.

### Implemented

- `kernel/sched/scheduler.c`: round-robin over one ready queue, driven by IRQ0.
  `scheduler_tick()` counts the slice and wakes sleepers; `scheduler_preempt()`
  is called from the IRQ0 handler *after* `pic_send_eoi()` and switches only a
  thread in state `RUNNING` when the 10-tick (100 ms) slice is used up.
- `kernel/sched/scheduler.c`: sleep list and zombie list. `thread_sleep_ms()`
  blocks the caller until a timer tick; a woken thread is pushed to the *head*
  of the ready queue and a reschedule is requested immediately, so a sleep does
  not wait for a whole round of threads.
- `kernel/sched/scheduler.c`: reaping. A thread that exits cannot free the
  stack it is still running on, so it becomes a zombie; a later switch from a
  different stack frees the stack and the control block. The new
  `scheduler_reap_all()` lets the idle thread drain the list.
- `kernel/sched/thread.c`: thread creation now sets an initial `RFLAGS` with
  `IF` set, and `thread_live_count()` reports created minus finished threads.
- `kernel/sched/context_switch.S`: RFLAGS is saved and restored as part of the
  thread context. Without it, a thread first switched in from inside the timer
  handler would start with interrupts disabled and never be preempted again.
- `kernel/include/echos/irq.h`: `irq_save_disable()` / `irq_restore()`, the
  kernel's only lock. Used by the scheduler queues, `kmalloc`/`kfree` (now
  wrappers over unlocked bodies) and `kprintf`, because a thread can now be
  preempted inside any of them.
- `kernel/main.c`: the demo is now two spinners that *never* call
  `thread_yield()` plus one sleeper. The idle thread idles in `hlt` and then
  yields immediately, so it does not hold a full slice while workers wait.
- `scheduler_run()` was deleted: with timer preemption there is no
  "run until the queue is empty" phase, and nothing called it.
- `scripts/boot-test.sh`: `check_order()` asserts log ordering, plus a numeric
  range check on the reported sleep duration.

### Verified output

```text
PASS: bios boot test (serial log: build/serial-bios.log)
PASS: uefi boot test (serial log: build/serial-uefi.log)
RESULT: both firmware paths booted EchOS
PASS: page-fault handler reported and panicked cleanly (log: build/serial-exceptions.log)
PASS: unexpected vector 48 reported and panicked, not swallowed (log: build/serial-unexpected-vector.log)
PASS: PS/2 keyboard and mouse events arrived on IRQ1/IRQ12 (log: build/serial-input.log)
```

New scheduler assertions, from `make test`:

```text
  ok    ticks slept for a 40 ms request = 5 (>= 3)
  ok    'Thread 1 : iteration 0' before 'Thread 0 : done'
  ok    'Thread 0 : iteration 1' before 'Thread 1 : done'
  ok    'Sleeper 0 : blocked' before 'Sleeper 0 : woke after'
```

BIOS scheduler transcript (`build/serial-bios.log`, CRLF trimmed):

```text
Scheduler : 3 threads created, 3 ready, 10-tick slice, preemptive
Scheduler : idle thread waiting for the workers
Thread 0 : iteration 0
Thread 1 : iteration 0
Sleeper 0 : blocked
Thread 0 : iteration 1
Sleeper 0 : woke after 4 ticks
Sleeper 1 : blocked
Thread 1 : iteration 1
Sleeper 1 : woke after 5 ticks
Sleeper    : done
Thread 0 : iteration 2
Thread 1 : iteration 2
Thread 0 : done
Thread 1 : done
Scheduler : all threads finished, 3 created, 3 reaped, 0 ready
Scheduler : thread stacks reclaimed, heap back to 144 bytes
Kernel idle: scheduler complete, timer running.
```

The last line is an assertion, not a report: `kmain` captures
`heap_used_bytes()` after `scheduler_init()` (the idle control block is the
only allocation at that point) and panics unless the value is restored after
the workers are reaped. Three leaked 8 KiB stacks could not pass unnoticed. The number quoted here is
from that build; `space`, `owner` and `on_reap` were added to the control
block later the same day, which took it to 176 bytes (see the next entry).
Either way it is `sizeof(struct thread)` — the idle thread's own control block.

OVMF produces the same order with both sleeps waking after 4 ticks. The sleep
count varies between 4 and 5 depending on where the block lands inside a tick,
which is why the test checks a range rather than an exact value.

### Bugs found and fixed during bring-up

- The first working preemption pass reported `Sleeper 0 : woke after 31 ticks`
  for a 40 ms sleep. The sleep itself was correct (the deadline was hit four
  ticks later), but the woken thread was appended to the tail of the ready
  queue and then had to wait behind two 100 ms spinner slices plus the idle
  thread's own unused slice. Fixed by queueing wakeups at the head, requesting
  a reschedule in the same tick, and making the idle thread yield right after
  it is woken by `hlt`. The same sleep now reports 4-5 ticks.
- `scheduler_preempt()` must not switch away from a thread that is not
  `RUNNING`. A thread woken by the same tick that requests the reschedule is
  `READY` while still being current, and it is on no queue: switching away
  from it would have lost it permanently. The preempt path now requires the
  `RUNNING` state and a non-empty ready queue.
- `schedule()` originally re-queued the previous thread only when it was
  `RUNNING`. With blocking in the picture, that silently dropped a thread that
  was already `READY`; the condition is now "anything but `BLOCKED` and not
  dead", which covers both states the switch can see.

### Not done, therefore not claimed

- No priorities, no per-thread accounting, no CPU affinity, no SMP. A woken
  sleeper jumps the queue; that is a latency fix, not a scheduling policy.
- Threads are kernel threads. There is no user mode, no syscall interface and
  no per-process address space, so every thread shares the kernel's tables.
- Still QEMU only; no physical hardware.

### Next

The rest of Milestone 7: user mode (ring 3), per-process address spaces and a
syscall entry path. *(Done in the previous entry.)*

---

## 2026-11-29 — Milestone 6: AHCI, FAT32 and a VFS, plus a PS/2 review

### PS/2 review fixes

- Print Screen's fake shifts (`0xE0 0x2A` / `0xE0 0x36`) no longer set or clear
  a shift modifier, and the six-byte Pause/Break sequence (`0xE1` prefix) is
  consumed instead of being decoded as Ctrl/Num Lock events.
- Left and right Ctrl/Alt are tracked separately, so releasing the right key
  no longer clears a modifier the left key is still holding.
- A `0xFE` (resend) reply now retransmits the byte instead of being read as a
  failure or silently skipped; the retry covers single-byte commands and the
  two-byte command/argument pairs for both devices.
- Numpad digits and operators decode when Num Lock is on.
- Release events now carry the character too (the decoder always fills
  `ascii`), which makes the trace and queue consumers symmetric; the self-test
  checks the release characters as well.

### Implemented

- `kernel/drivers/block.c`: block registry with 512-byte sector reads.
- `kernel/drivers/ahci.c`: PCI class 01.06 discovery, BAR5 mapping, port
  enumeration (`PI`, `SSTS.DET`, signature), port start, IDENTIFY DEVICE,
  READ DMA EXT with 48-bit LBA, polled completion, up to four disks
  registered as block devices. ATAPI ports are skipped.
- `kernel/fs/fat32.c`: BPB validation, FAT chain traversal, 8.3 directory
  lookup (long-name and volume-label entries skipped), cluster-by-cluster file
  reads, read-only.
- `kernel/fs/vfs.c`: mount table with longest-prefix matching, component-wise
  path resolution, node lookup/read API and `vfs_read_file()`.
- `scripts/mk-testdisk.sh` / `make testdisk`: 64 MiB FAT32 image with
  `/HELLO.TXT` built with mtools. `scripts/run-qemu.sh` attaches it as an
  `ide-hd` on the q35 AHCI controller; every boot test uses it.
- Boot tests now assert the AHCI banner, a disk with at least 100,000 sectors,
  the FAT32 geometry, and the file read with matching contents.

### Verified output

```text
PASS: bios boot test (serial log: build/serial-bios.log)
PASS: uefi boot test (serial log: build/serial-uefi.log)
RESULT: both firmware paths booted EchOS
PASS: page-fault handler reported and panicked cleanly (log: build/serial-exceptions.log)
PASS: unexpected vector 48 reported and panicked, not swallowed (log: build/serial-unexpected-vector.log)
PASS: PS/2 keyboard and mouse events arrived on IRQ1/IRQ12 (log: build/serial-input.log)
```

BIOS storage bring-up (`build/serial-bios.log`, CRLF trimmed):

```text
Disk        : QEMU HARDDISK, 131072 sectors (64 MiB), LBA48
AHCI        : HBA rev 1.0 at 0x00000000febd5000, 6 ports, 1 SATA disk(s)
FAT32       : volume ECHOS, 512-byte sectors, 512-byte clusters, 129022 clusters
VFS test    : /HELLO.TXT 27 bytes, contents match
Storage/FS  : FAT32 at / (read-only), /HELLO.TXT verified
```

Under OVMF the same kernel reports the ABAR at a different address and the
same 131072-sector disk, FAT32 geometry and verified file.

### Bugs found and fixed during bring-up

- The first AHCI model-string decode assumed low-byte-first ATA words and
  printed the model reversed (`EQUMHRADDSIK`). ATA stores the first character
  in the high byte; correcting the order produced `QEMUHARDDISK`. A second
  fix stopped the code from dropping interior spaces, giving `QEMU HARDDISK`.
- The AHCI driver initially wrote the whole 32-bit value read from PCI config
  offset 0x04 back to the command register. The upper half is read-only
  status, so it is now masked and only the command bits are written.

### Not done, therefore not claimed

- No physical hardware. Storage was verified in QEMU only, against one mtools
  image.
- Read-only, FAT32-only, 8.3 names, no partition tables, no long names, no
  timestamps/attributes in the VFS, one mounted filesystem at `/`.
- AHCI is polled, one sector per command, no NCQ, port multiplier, hotplug or
  interrupt completion; the driver records up to four disks but FAT32 is only
  mounted on the first.

### Next

Milestone 7: scheduler, threads, context switching, user mode and syscalls.

---

## 2026-11-29 — Milestone 5 complete: PS/2 keyboard and mouse, plus a review pass

### Reviewed and fixed before adding input

- `kmalloc()`/`krealloc()` accepted sizes near `SIZE_MAX`: rounding the size up
  to 16 bytes could wrap to zero and hand back a tiny block for a huge
  request. Both now reject any size larger than the heap range.
- The heap self-test read `*a` after `kfree(a)` (use-after-free in the test
  itself). It now asserts that the 80-byte allocation is served from the
  coalesced region `a` used to occupy, which tests the intended property
  without touching freed memory.
- `pmm_reserve()` now refuses ranges whose end wraps around the address space
  instead of silently reserving nothing.
- `map_table()` in the ACPI driver mapped a table's header page twice when
  the table fit inside that page. It now reuses the header mapping.

### Implemented

- `kernel/drivers/ps2.c`: i8042 bring-up (disable ports, drain, controller
  self-test, keyboard/aux interface tests, config with IRQ1/IRQ12 and clocks,
  translation on), keyboard decode and mouse packet decode, 64-entry event
  queues, IRQ1/IRQ12 entry points, and a decode self-test run at every boot.
- Keyboard: device set to set 2, controller translates to set 1 (the
  combination real keyboards and USB-legacy emulation implement). Modifiers,
  US layout, shifted symbols, Caps Lock, `0xE0`-prefixed keys, press and
  release events.
- Mouse: IntelliMouse sample-rate sequence for 4-byte wheel packets, 3-byte
  fallback, signed deltas from the flags sign bits, button and overflow
  decoding, resynchronisation on a bad first byte.
- IRQ2 (slave cascade), IRQ1 and IRQ12 are unmasked by the driver; the boot
  line reports the resulting PIC mask `0xeff8`. Both IRQ handlers drain the
  shared output buffer and route bytes by the AUX status bit.
- `scripts/test-input.sh` (`make test-input`, also part of `make test`) boots
  a dedicated Limine entry with input tracing and drives the QEMU monitor with
  `sendkey a`, `sendkey shift-b`, `mouse_move 30 -10`, `mouse_button 1` and
  `mouse_button 0`.

### Verified output

```text
PASS: bios boot test (serial log: build/serial-bios.log)
PASS: uefi boot test (serial log: build/serial-uefi.log)
RESULT: both firmware paths booted EchOS
PASS: page-fault handler reported and panicked cleanly (log: build/serial-exceptions.log)
PASS: unexpected vector 48 reported and panicked, not swallowed (log: build/serial-unexpected-vector.log)
PASS: PS/2 keyboard and mouse events arrived on IRQ1/IRQ12 (log: build/serial-input.log)
```

BIOS bring-up (`build/serial-bios.log`):

```text
PIC         : remapped to 0x20-0x2F, mask 0x000000000000fffe
PS/2        : controller OK, keyboard present, mouse present (wheel), PIC mask 0x000000000000eff8
PS/2 test   : scancode translation and mouse packet decode OK
Input IRQs  : keyboard 1, mouse 1
```

Injected input (`build/serial-input.log`), i.e. events that travelled
QEMU PS/2 device -> IRQ1/IRQ12 -> PIC -> IDT -> driver:

```text
SELFTEST    : input tracing enabled
Input trace : key 'a' down
Input trace : key code 0x1e up
Input trace : key code 0x2a down
Input trace : key 'B' down
Input trace : key code 0x30 up
Input trace : key code 0x2a up
Input trace : mouse dx=30 dy=10 buttons=0x0 wheel=0
Input trace : mouse dx=0 dy=0 buttons=0x1 wheel=0
Input trace : mouse dx=0 dy=0 buttons=0x0 wheel=0
```

### Bugs found and fixed during bring-up

- The first PS/2 draft set the keyboard to scancode set 1 while also leaving
  the controller's translation bit on. Translation expects set 2 and would
  garble set 1, so the device is now set to set 2 with translation enabled.
- The mouse decode self-test initially fed sign bits in the wrong byte and
  expected `dy = -32` from magnitude `0x20`; the decoder was right (a signed
  9-bit delta of -32 is `0xFFE0`, i.e. sign flag plus byte `0xE0`) and the
  fixture was corrected. The failure was real evidence the self-test runs.
- IRQ12 alone is not enough for the mouse: the slave PIC must reach the CPU
  through IRQ2, so the driver opens the cascade line too. The reported mask
  `0xeff8` shows IRQ0, IRQ1, IRQ2 and IRQ12 open.

### Not done, therefore not claimed

- No physical hardware test. Input was verified in QEMU only, using injected
  events; a real keyboard/mouse controller may differ in timing and in which
  command bytes it acknowledges.
- US layout only; no keymap, no typematic configuration, no numpad digits,
  Pause/Break ignored. Events are queued but no shell or cursor consumes
  them yet, and only PS/2 input exists (no USB HID).

### Next

Milestone 6: AHCI block devices, FAT32 and a VFS.

---

## 2026-11-29 — Milestone 5: boot-structure reservation, kernel heap, ACPI and PCI

### Implemented

- `kernel/boot/bootinfo.c`: the single Limine request table now lives here
  (including a new RSDP request) and `bootinfo_reserve()` marks every response
  structure, pointer array, memmap entry and string the kernel keeps reading
  as used. Limine returns HHDM virtual pointers, so the reservation path
  translates them to physical addresses before calling `pmm_reserve()`.
- `kernel/mm/heap.c`: page-backed heap in a 512 MiB virtual range at
  `0xffffffffa0000000`, grown in 64 KiB chunks, with boundary-tagged blocks,
  first-fit allocation, splitting, immediate coalescing and
  `kmalloc`/`kcalloc`/`krealloc`/`kfree`. Heap pages are writable,
  non-executable and allocated on demand.
- `kernel/drivers/acpi.c`: RSDP validation (signature, base checksum,
  extended checksum), RSDT/XSDT walk with per-table checksum, MADT parsing
  (CPUs, enabled CPUs, I/O APICs, local APIC address) and MCFG parsing (ECAM
  base, segments). Tables are mapped through the VMM device window and byte
  offsets inside a page are preserved.
- `kernel/drivers/pci.c`: configuration mechanism #1, full 256-bus/32-slot
  enumeration with multi-function handling, device table and
  `pci_find_class()` for later drivers.
- `kernel/main.c`: boots the heap and runs its self-test, then ACPI and PCI;
  boot report gains `Bootinfo`, `Heap`, `ACPI` and `PCI` lines.
- Boot tests now require those lines and range-check the counts: at least 8
  Limine structures reserved, heap free after the self-test, 3 ACPI tables,
  1 CPU and 3 PCI devices, on both firmwares.

### Verified output

```text
PASS: bios boot test (serial log: build/serial-bios.log)
PASS: uefi boot test (serial log: build/serial-uefi.log)
RESULT: both firmware paths booted EchOS
PASS: page-fault handler reported and panicked cleanly (log: build/serial-exceptions.log)
PASS: unexpected vector 48 reported and panicked, not swallowed (log: build/serial-unexpected-vector.log)
```

BIOS (`build/serial-bios.log`, CRLF trimmed):

```text
PMM         : 130936 frames total, 130079 free (508 MiB usable)
Bootinfo    : 34 structures reserved (912 bytes)
VMM test    : frame 0x000000000010d000 at 0xfffffffff0000000, read back OK
Heap        : 64 KiB mapped at 0xffffffffa0000000, 64 KiB chunks on demand
Heap test   : read back OK, 65488 bytes free of 65536 mapped
ACPI        : RSDP rev 0 (RSDT) at 0x00000000000f52c0, 5 tables
ACPI tables : FACP APIC HPET MCFG WAET
ACPI APIC   : 1 CPU(s), 1 enabled, 1 I/O APIC, local APIC 0x00000000fee00000
ACPI MCFG   : ECAM base 0x00000000b0000000, 1 segment(s)
PCI         : 6 devices on 1 bus(es), config mechanism #1
```

Frame totals and kernel load addresses vary slightly from boot to boot because
Limine places its own structures differently; the boot test asserts minimums,
not these exact numbers.

UEFI (`build/serial-uefi.log`):

```text
PMM         : 130679 frames total, 118031 free (461 MiB usable)
Bootinfo    : 48 structures reserved (1360 bytes)
VMM test    : frame 0x0000000000116000 at 0xfffffffff0000000, read back OK
Heap        : 64 KiB mapped at 0xffffffffa0000000, 64 KiB chunks on demand
Heap test   : read back OK, 65488 bytes free of 65536 mapped
ACPI        : RSDP rev 2 (XSDT) at 0x000000001f77e014, 6 tables
ACPI tables : FACP APIC HPET MCFG WAET BGRT
ACPI APIC   : 1 CPU(s), 1 enabled, 1 I/O APIC, local APIC 0x00000000fee00000
ACPI MCFG   : ECAM base 0x00000000e0000000, 1 segment(s)
PCI         : 6 devices on 1 bus(es), config mechanism #1
```

### Bugs found and fixed during bring-up

- The Milestone 4 allocator reserved `(uint64_t)memmap` — an HHDM virtual
  address — so `pmm_reserve()` clamped it past `total_frames` and reserved
  nothing at all. Reservation now converts to physical first; the boot test's
  `Bootinfo` count makes the structures visible.
- ACPI initially read zeros because `map_physical()` returned the start of the
  mapped page and dropped the offset of the table inside it. On BIOS the RSDP
  is at `0x000f52c0`, 0x2c0 into its page, so the signature check failed there
  while passing under UEFI (where the RSDP happened to be page-aligned).
  Fixed by adding the offset back to the mapped virtual address.
- MCFG parsing first read the allocation record 8 bytes early (at the end of
  the header instead of after its reserved field), reporting ECAM base 0. It
  now reports `0xb0000000` on BIOS and `0xe0000000` under OVMF.

### Not done, therefore not claimed

- No keyboard or mouse driver yet; IRQ1/IRQ12 stay masked, and the Milestone 5
  hardware work is not complete.
- No physical hardware test. The heap has no locking or SMP support, never
  returns pages to the frame allocator and panics on a double free.
- The ECAM region MCFG describes is reported, not used: PCI still goes through
  the legacy configuration ports.

### Next

Finish Milestone 5 with PS/2 keyboard and mouse drivers on IRQ1/IRQ12, then
move to storage (AHCI, FAT32, VFS) in Milestone 6.

---

## 2026-11-29 — Milestone 4: frame allocator, VMM, and a real panic for unused vectors

### Implemented

- `kernel/mm/pmm.c`: bitmap frame allocator over the Limine memory map, one
  bit per 4 KiB frame, 64 GiB range (2 MiB bitmap). Only usable ranges are
  released; low 1 MiB, the kernel image and the Limine structures the kernel
  still reads are reserved explicitly.
- `kernel/mm/vmm.c`: builds a 4-level hierarchy from allocator frames, maps
  the kernel image per section (text RX, rodata R, data RW, NX on the
  non-executable parts), direct-maps every RAM region at the HHDM offset
  (2 MiB interior pages, 4 KiB edges), maps the framebuffer and device MMIO
  in an uncached window, then loads the new PML4 into CR3.
- `vmm_map_mmio()` replaces the Milestone 3 bootstrap mapping;
  `kernel/arch/x86_64/mmio.c` and its header are deleted, and the local APIC
  now asks the VMM for its page.
- Boot-time self-test in the normal image: allocate a frame, map it at
  `0xfffffffff0000000`, write/read a marker, translate it, unmap, free.
- IDT fix: vectors 48-254 each get their own assembly stub (generated with
  GAS `.altmacro`/`.rept`), so an unexpected vector is reported as itself and
  panics. Previously all of them shared one stub that pushed 255, which the
  dispatcher treated as the local APIC's spurious vector and silently
  swallowed. Only vector 255 is still counted rather than reported.
- Tests: boot expectations now require the PMM, VMM and `VMM test` lines on
  both firmwares, and a third Limine entry (`echos.selftest=vector48`)
  executes `int $48` so `make test` proves the fix.

### Findings during bring-up

1. **The MMIO window's end address overflowed to zero.** With the window
   defined as `0xffffffffc0000000 + 1 GiB`, the bound check computed
   `2^64 == 0`, so `vmm_map_mmio()` refused every mapping. The symptom was not
   a fault but a quiet `APIC : not available` and no timer ticks at all,
   because LINT0 stayed masked. The window is now 512 MiB
   (`limit = 0xffffffffe0000000`) and the check is written as
   `total > VMM_MMIO_LIMIT - start`.
2. **Switching CR3 loses the framebuffer unless it is mapped.** Limine's
   framebuffer lives in an MMIO aperture, not in RAM, so the new tables would
   not cover the address the console was already using. `kmain` maps it at the
   exact virtual address Limine reported, uncached, before `vmm_activate()`.
3. **A shared "default" stub cannot know the vector.** The only place that
   knows which vector was entered is the stub itself, so vectors 48-254 got
   generated stubs instead of one default gate. The assembler generates the
   symbol names and immediates; no source is generated at build time.

### Verification (actual runs)

```text
PASS: bios boot test (serial log: build/serial-bios.log)
PASS: uefi boot test (serial log: build/serial-uefi.log)
RESULT: both firmware paths booted EchOS
PASS: page-fault handler reported and panicked cleanly (log: build/serial-exceptions.log)
PASS: unexpected vector 48 reported and panicked, not swallowed (log: build/serial-unexpected-vector.log)
```

Subsystem output after the change (BIOS, 512 MiB guest):

```text
GDT         : loaded (CS 0x08, DS 0x10, user segments, TSS 0x28)
IDT         : 256 vectors installed (0-31 exceptions, 32-47 IRQ, IST1)
PMM         : 130920 frames total, 130081 free (508 MiB usable)
VMM         : 4-level paging, CR3 0x0000000000100000 (13 tables, NX on)
VMM test    : frame 0x000000000010d000 at 0xfffffffff0000000, read back OK
APIC        : enabled (xAPIC id 0, LINT0 ExtINT)
PIC         : remapped to 0x20-0x2F, mask 0x000000000000fffe
PIT         : channel 0, 100 Hz (divisor 11931, mode 3)
...
Timer ticks : 101 at 100 Hz (1010 ms of measured uptime)
Tick check  : 100 ticks observed (target 100) - IRQ0 active
Spurious IRQ: 0
```

Under OVMF the same kernel reports its own frame counts for that memory map
(`PMM : 130679 frames total, 118049 free (461 MiB usable)`, 22 page tables)
and still reaches 101 timer ticks on its own tables.

Unexpected-vector self-test:

```text
SELFTEST    : raising unexpected vector 48
Unexpected interrupt vector 48 (rip=0xffffffff80000bc1)
*** KERNEL PANIC ***
unexpected interrupt
System halted. Reset the machine to boot again.
```

The framebuffer screenshot was regenerated from a running guest
(`documentation/screenshots/qemu-bios-framebuffer.png`) and shows the PMM,
VMM and VMM-test lines on screen.

### Not done, therefore not claimed

- No heap, no demand paging, no user address spaces; page-table frames are
  never returned to the allocator.
- NX is enabled and reported, but no test deliberately executes from a data
  page or writes to a read-only page, so enforcement is implemented, not
  proven.
- Only 4-level paging; LA57 machines are refused with a panic.
- Still QEMU only: no physical hardware has been booted.
- The double-fault IST path remains unexercised.

### Next

Milestone 5: PCI and ACPI enumeration, a kernel heap on top of the frame
allocator, then keyboard and mouse drivers.

---

## 2026-11-28 — Milestone 3 completed: interrupts and time

### Implemented

- Own GDT with kernel/user code+data descriptors and a 64-bit TSS
  (`rsp0` + double-fault IST1). CS/SS reload via far return; `ltr` loads the
  TSS.
- 256-entry IDT: exception gates 0-31, IRQ gates 32-47, second-chance stub for
  the rest, APIC spurious vector 255. Assembly stubs normalise the frame so
  exceptions with and without a CPU error code share one C struct.
- Page-fault reporting with CR2 and present/write/user decode; double fault on
  the IST stack; clean panic for every unhandled vector.
- 8259 PIC remapped to 0x20-0x2F, everything masked except IRQ0.
- Local APIC brought up in virtual-wire mode (LINT0 = ExtINT, unmasked).
- PIT channel 0 at 100 Hz with a real tick counter; interrupts enabled and a
  100-tick wait in `hlt` proving IRQ0 is arriving.
- Bootstrap 2 MiB uncached MMIO mapping to reach the LAPIC before the VMM
  exists.
- Test coverage: tick counts parsed from the serial log and range-checked, plus
  a deliberate page-fault boot entry (`make test-exceptions`).

### The two findings that mattered

1. **Limine masks the local APIC's LVT entries, including LINT0.** With the PIC
   programmed correctly and `sti` executed, the kernel received no interrupts
   at all. QEMU's monitor made the cause obvious:

   ```text
   pic0: irr=01 imr=fe isr=00 hprio=0 irq_base=20 ...
   ```

   IRQ0 was pending in the IRR with the line unmasked and IRQ delivery base
   correct, but the CPU never took it because LINT0 (the virtual-wire ExtINT
   input) was masked. Enabling the APIC and installing LINT0 as an unmasked
   ExtINT input fixed it. A temporary software `int $32` had already proved
   the IDT, stub and EOI path worked (``ticks after int $32 = 1``), which
   narrowed the fault to delivery rather than handling.
2. **Limine's HHDM maps RAM, not MMIO.** The first APIC attempt page-faulted at
   `0xffff8000fee000f0`: HHDM base + 0xFEE00000 + register offset. Instead of
   pretending the VMM existed, the kernel gained a small bootstrap mapping that
   extends the live PML4 with one 2 MiB page (PWT/PCD set, static tables, fixed
   virtual slot). It is documented as temporary and is replaced in Milestone 4.

### Verification (actual runs)

```text
PASS: bios boot test (serial log: build/serial-bios.log)
PASS: uefi boot test (serial log: build/serial-uefi.log)
RESULT: both firmware paths booted EchOS
PASS: page-fault handler reported and panicked cleanly (log: build/serial-exceptions.log)
```

Timer assertions, identical on both firmwares:

```text
ok    PIT frequency (Hz) = 100 (>= 100)
ok    timer ticks at exit = 101 (>= 100)
ok    ticks observed by wait = 100 (>= 100)
```

Boot serial output after the change (BIOS):

```text
GDT         : loaded (CS 0x08, DS 0x10, user segments, TSS 0x28)
IDT         : 256 vectors installed (0-31 exceptions, 32-47 IRQ, IST1)
APIC        : enabled (xAPIC id 0, LINT0 ExtINT)
PIC         : remapped to 0x20-0x2F, mask 0x000000000000fffe
PIT         : channel 0, 100 Hz (divisor 11931, mode 3)
...
Interrupts  : enabled
Timer ticks : 101 at 100 Hz (1010 ms of measured uptime)
Tick check  : 100 ticks observed (target 100) - IRQ0 active
Spurious IRQ: 0

Kernel idle: interrupts enabled, timer running.
```

Page-fault self-test output:

```text
SELFTEST    : writing to unmapped address 0x00000000dead0000
EXCEPTION 14: Page fault
  error=0x0000000000000002 rip=0xffffffff80000417 cs=0x0000000000000008 rflags=0x0000000000000286 rsp=...
  cr2=0x00000000dead0000 (faulting address)
  page not present, kernel mode
*** KERNEL PANIC ***
unhandled CPU exception
System halted. Reset the machine to boot again.
```

The framebuffer console was re-checked with a QEMU `screendump`; status lines
were shortened to fit the 80-column console (they used to wrap mid-line).
Screenshot: `documentation/screenshots/qemu-bios-framebuffer.png`.

### Not done, therefore not claimed

- The double-fault gate is installed on IST1 but has not been triggered; a
  deliberate double fault would require corrupting the kernel stack.
- No physical hardware has been booted. All interrupt and timer evidence is
  from QEMU (SeaBIOS and OVMF).
- Keyboard IRQ1 remaining masked until the keyboard driver exists.
- No APIC timer, I/O APIC routing or SMP; no scheduler, allocator or user mode
  yet.

### Next

Milestone 4: parse the Limine memory map into a frame bitmap, build the
physical frame allocator, add a virtual memory manager that can map arbitrary
pages (retiring `mmio_map_bootstrap`), and enable the NX/WP protections that
the higher-half layout already allows.

---

## 2026-11-28 — Milestone 1 and 2 completed

### Environment

Development happened on an Ubuntu 24.04 (noble) x86_64 machine **without root
and without a preinstalled cross-compiler, xorriso or QEMU**.

Decisions taken because of that, and why they are still sound:

1. **Host gcc as the freestanding compiler.** `x86_64-elf-gcc` is preferred
   and picked up automatically when present (`CROSS ?= x86_64-elf-`, and
   `make toolchain` reports which compiler is in use). The kernel is compiled
   `-ffreestanding -nostdinc -nostdlib` and links only `libgcc`, so a host
   gcc that targets x86_64 emits the identical kind of ELF image and never
   touches the host libc. Used: GCC 13.3.0.
2. **Rootless test toolchain.** QEMU 8.2.2, xorriso 1.5.6, mtools and OVMF
   were fetched from the Ubuntu archive as `.deb` files and extracted with
   `dpkg-deb` into a private prefix. `scripts/bootstrap-toolchain.sh` records
   and repeats this; on a root machine it simply installs the packages.
   Two non-obvious details found while doing it and now handled by the
   scripts:
   - QEMU needs `QEMU_MODULE_DIR` pointing at the prefix's
     `usr/lib/x86_64-linux-gnu/qemu` (otherwise it dies with
     `could not load module for type 'tcg-accel-ops'`).
   - The BIOS/option ROM search path must contain SeaBIOS, QEMU's VGA ROMs
     and the iPXE ROMs in one directory (`-L`), otherwise QEMU fails with
     `could not load PC BIOS 'bios-256k.bin'` or
     `failed to find romfile "efi-e1000e.rom"`.
3. **Limine 12.11.2 pinned by SHA-256**, downloaded at build time by
   `scripts/fetch-limine.sh`, never vendored. `include/limine.h` is taken
   from the same tag, so the protocol structures cannot drift from the
   bootloader. Base revision **6** is requested and enforced.
4. **Bitmap font.** No console font was installed on the build machine, so
   the public-domain `font8x8_basic` (Daniel Hepper) is used for the
   framebuffer console, generated once into `kernel/gfx/font8x8_basic.h` with
   its attribution.

### Implemented

- Source tree, linker script, Makefile, ISO script, QEMU script, boot tests,
  documentation.
- x86_64 entry stub (`kernel/arch/x86_64/entry.S`) with a 64 KiB stack.
- Higher-half ELF64 kernel linked at `0xffffffff80000000` with three
  page-aligned PT_LOAD segments.
- Limine request handling: bootloader info, firmware type, memory map, HHDM,
  framebuffer, executable address; base revision check that panics instead
  of guessing.
- Polled 16550 UART driver on COM1 with a loopback self-test and bounded
  transmit waits.
- Framebuffer text console: 8x8 glyphs at 2x scale, channel masks read from
  the framebuffer description, scrolling, colour changes.
- `kprintf` with `%s %c %d %i %u %x %X %p`, width and zero padding.
- Panic handler that reports on both outputs and halts.
- Hybrid BIOS/UEFI El Torito ISO, with El Torito verification in the build
  script before it reports success.

### Verification (actual runs)

`make iso`:

```text
Limine archive checksum OK
building Limine host tool
Limine 12.11.2
Limine BIOS stages installed successfully.
built build/echos.iso (4403200 bytes, BIOS + UEFI)
```

`make test`:

```text
================ BIOS boot test ================
booting bios in QEMU (up to 35s)
  ok    =================================
  ok    EchOS v0.1
  ok    Bootloader: Limine
  ok    Architecture: x86_64
  ok    Firmware: Detected
  ok    Memory: Detected
  ok    Framebuffer: Detected
  ok    Kernel initialization complete.
  ok    EchOS is running.
PASS: bios boot test (serial log: build/serial-bios.log)

================ UEFI boot test =================
booting uefi in QEMU (up to 35s)
  ok    ... (same required lines) ...
PASS: uefi boot test (serial log: build/serial-uefi.log)

RESULT: both firmware paths booted EchOS
```

BIOS serial report (`build/serial-bios.log`, CRLF trimmed):

```text
Bootloader  : Limine 12.11.2
Firmware    : BIOS
CPU         : AuthenticAMD
Framebuffer : 1280x800 32 bpp, 4000 KiB
HHDM offset : 0xffff800000000000
Kernel      : virtual 0xffffffff80000000 physical 0x000000001ff2f000
```

UEFI serial report confirms the same kernel under OVMF:

```text
Bootloader  : Limine 12.11.2
Firmware    : UEFI (64-bit)
HHDM offset : 0xffff800000000000
Kernel      : virtual 0xffffffff80000000 physical 0x000000001bc17000
```

Framebuffer check (QEMU `screendump` after boot) confirmed the console draws
the banner and boot report on screen at 1280x800, with the dark background and
light foreground colours produced through the framebuffer's channel masks.
Saved as `documentation/screenshots/qemu-bios-framebuffer.png`.

### Bugs found and fixed during bring-up

- `uint64_t`/`int64_t` typedef collisions with GCC's `stdint.h` (pulled in by
  `limine.h`): the freestanding types header now uses the compiler's
  `__UINT64_TYPE__`-style builtins so both agree.
- `panic()` reported `'noreturn' function does return` because the halt loop
  was not marked `noreturn`; fixed in `echos/io.h`.
- `entry.S` produced a linker warning about a missing `.note.GNU-stack`
  section; the section is now emitted explicitly.
- The memory report first summed every memory-map entry and reported
  "13059 MiB" for a 512 MiB guest, because reserved entries describe MMIO
  apertures far above RAM. It now reports usable bytes plus the top of usable
  RAM, which matches the configured guest size.
- QEMU failed to start at all until `QEMU_MODULE_DIR` and the ROM search path
  were set (see above).

### Not done, therefore not claimed

- No physical hardware has been booted; the keyboard, USB, storage and GPU
  paths of real machines are untested.
- No GDT/IDT/exceptions, timer, allocator, scheduler, user mode, filesystem,
  network or desktop. `documentation/STATUS.md` lists them as NOT STARTED.

### Next

Milestone 3: load a GDT and TSS, build an IDT with exception handlers
(including double fault and page fault with a dedicated IST stack), route the
PIC/APIC, bring up the PIT for a real uptime counter, and extend the boot test
to assert on timer ticks.

---

## 2026-11-28 — Milestone 1: kickoff

Project scope recorded, architecture chosen (modular monolithic, higher-half
x86_64, Limine, C17 + assembly, GNU make), and the decision made to build
only what can be compiled and boot-tested — no placeholder subsystems, no
simulated hardware.

Constraint recorded up front: no physical test machine is attached to this
development environment, so every boot claim is a QEMU claim until hardware
testing is actually performed.
