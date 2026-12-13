# Firefox on echOS

Firefox cannot launch on echOS yet. The experimental kernel interface
`elf_map_pair` maps a position-independent x86-64 executable and a supplied
Linux dynamic linker into a fresh user address space. It checks the
interpreter name, adjusts load addresses and entry points, and uses the
existing page permissions and overlap checks. Static ET_EXEC applications keep their original load path.
Programs with the uppercase `.PIE` suffix can also execute through a
small echOS interpreter.

## Run the dynamic linking test

Open Terminal in the desktop and type `linux`. The test runs
`/BIN/LINUX.PIE` in a child process. It resolves `module_pid` from
`/MANDEL.SO`, checks the result against Linux getpid, opens its own
absolute path, compares the ELF magic using pread64, read and mmap,
and verifies the mapping after close. The program exits with status
zero only if these checks and munmap succeed.

To test the same binary on an x86-64 Linux host with glibc, run

```sh
make user
LD_LIBRARY_PATH="$PWD/build/user/bin" "$PWD/build/user/bin/LINUX.PIE"
```

Only LINUX.PIE and MANDEL.SO in this example are portable between the
two systems. FRACTAL.PIE uses native echOS graphics calls and runs on
echOS. Both applications name the conventional x86-64 interpreter.
echOS checks this name and maps its own `/BIN/LD.SO` at a fixed base.
AT_BASE points to the interpreter, AT_ENTRY to the program and AT_PHDR
to its mapped header table. The interpreter binds a single DT_NEEDED
library from the root of the volume using an uppercase short name.
It resolves R_X86_64_JUMP_SLOT function imports eagerly and supports
relative relocations. Use trusted freestanding programs only. This is
a limited ABI with no general Linux library search or version resolution.

## Reproduce the mapping test

From the repository root with the normal build and QEMU tools installed,
supply the actual Firefox ELF file and the corresponding Linux linker.
On Debian amd64, for example, run

```sh
scripts/test-firefox-loader.sh /usr/lib/firefox-esr/firefox-esr /lib64/ld-linux-x86-64.so.2
```

The test embeds both files in a local kernel under `build/firefox-test/`.
Keep this test ISO private. It boots in BIOS and UEFI, tests mapping and
cleanup, checks that a nested interpreter is rejected, and runs the
standard loader self-tests. It never transfers control to the linker.
A test with Debian Firefox ESR 153.8.0 mapped 147 pages for the executable
and 56 for the linker. These counts vary across builds.

## Compatibility features available now

* The x86-64 SYSCALL instruction uses a dedicated entry path on the
  current single-CPU kernel. Native programs still use INT 0x80. Linux
  numbers for read, write, open, openat, pread64, close, private mmap, mprotect,
  munmap, sched_yield, nanosleep, getpid, getppid, gettid, exit,
  exit_group and monotonic clock_gettime map to echOS operations.
  Open requires an absolute path and supported flags. Openat requires
  AT_FDCWD. Reads are limited to 4096 bytes per call. Private file
  mappings are eager copies of up to 2 MiB with page-aligned file
  offsets. They cannot extend beyond the final file page. Changes
  never write back to disk. MAP_FIXED and MAP_SHARED are unsupported.
  Unknown numbers return -ENOSYS. Native transfer limits, error codes,
  mapping restrictions and timer granularity still apply. The process
  has one kernel thread, so gettid currently returns its PID.
* The user-space module loader accepts trusted ELF64 shared objects
  smaller than 2 MiB, with SysV hash tables, global functions and
  R_X86_64_RELATIVE relocations. It rejects dependencies, TLS and
  constructors. It cannot load libxul or glibc. Use module_open,
  module_function and module_close for explicit module loading.
* The fiber API runs cooperative workers on separate caller-owned
  stacks. It saves integer callee-saved registers. Workers share
  errno, floating-point state and the calling kernel thread. A blocking
  call stalls all workers. This is not a pthread implementation.
* Fractal passes rows of a native window surface to MANDEL.SO, a
  freestanding shared library built without echOS headers. The library
  uses Linux SYSCALL directly. The graphics regression test checks
  getpid, sched_yield, unknown calls and the completed row counts.
  This surface interface does not implement X11, Wayland or GTK.
* ECHOS_DISK_MIB=256 make live-iso builds a 256 MiB RAM-backed FAT32
  filesystem. This capacity increase does not change the ELF mapping limit.

## Remaining work

The system glibc dynamic linker still needs a richer startup stack
including AT_RANDOM, more filesystem calls and support for reserving
and replacing address ranges. The bundled interpreter does not
implement transitive dependencies, TLS, constructors or symbol versions.

Firefox also needs file-backed mappings large enough for libxul, thread-local
storage, threads and futexes, IPC, sockets, a compatible graphics and input
backend, font services and process isolation. The default live disk is
64 MiB. The tested libxul.so alone occupies about 176 MiB.
