# Native Firefox startup on echOS

The optional runtime image runs the unmodified Debian amd64 Firefox ESR
executable, glibc linker and shared libraries in ring 3 on the echOS kernel.
In Aurora Terminal, `firefox --version` starts a child process and displays
the bytes it writes to a pipe. The version check works offline. No Linux
kernel, host browser or remote display is involved.

The tested build printed `Mozilla Firefox 153.8.0esr` and exited with status
zero. This proves command-line startup through the Firefox libraries,
including `libxul.so`. The experimental `firefox --window` command reaches the
display check. Use the built-in Browser for web pages while Firefox display
integration is under development.

## Build a local image

Use a trusted Debian amd64 installation with the normal echOS toolchain,
Python 3.11 or later, a host C compiler with glibc development files,
binutils, mtools, Firefox ESR and its installed shared-library dependencies.
The reference build used glibc 2.41. Select the ELF executable alongside
`dependentlibs.list`. The launcher script in `/usr/bin` cannot be used as an ELF file.

```sh
make firefox-iso FIREFOX_ELF=/usr/lib/firefox-esr/firefox-esr
ECHOS_MEMORY=1536M ECHOS_DISK=none \
  ECHOS_ISO=build/firefox-run/echOS-Live.iso scripts/run-qemu.sh bios
```

For VMware Workstation, `make firefox-vmware` writes
`build/firefox-run/echOS-Firefox-VMware.zip`. Extract the entire archive,
open `echOS-Firefox.vmx` and start the guest. The template uses BIOS, one
vCPU, 1536 MiB of RAM and no network adapter. The VM must expose RDRAND.
Press **Ctrl+Space**, type **Terminal**, press **Enter** and run
`firefox --version`. Allow several seconds for loading.

The build follows ELF DT_NEEDED names using readelf and the Firefox
dependency manifest. It searches the application directory and
`/lib/x86_64-linux-gnu` (overridable with `ECHOS_GNU_LIB`). It copies only
runtime binaries, the manifest and libraries into a 256 MiB FAT32 Live
filesystem. It never imports the host's Firefox profile. These private
builds contain third-party binaries. Keep them under `build/firefox-run`
and separate from the public release. The standard 64 MiB Live package
does not require or ship Firefox.

## Verify the runtime

```sh
make test-firefox-runtime FIREFOX_ELF=/usr/lib/firefox-esr/firefox-esr
```

The test builds a separate diagnostic boot image and runs it under both
BIOS and UEFI. A glibc PIE checks the startup stack, entropy, TLS, guard
pages, file access, memory replacement, Mozilla SQLite via dlopen, pthread
joins, a pipe round trip and exit with a blocked reader. The next run uses
the real linker's dependency trace. The final run requires the Firefox
version string and a clean exit. The kernel checks thread, process, user
frame, address space, file, pipe, blocked waiter and heap baselines after
each run. A user fault fails the test.

A third boot opens Aurora Terminal on the private desktop image and runs
the command, followed by the original Linux PIE demo. Inspect the logs
`bios.log`, `uefi.log`, `terminal.log` and the screenshot `terminal.ppm`
under `build/firefox-run`. The diagnostic executable is only installed in
the test ISO.

## Kernel support and limits

* Uppercase `.GNU` selects the fixed interpreter `/LIB/LD.SO` after the
  existing x86-64 ELF pair checks. The kernel supplies AT_RANDOM, AT_EXECFN,
  AT_CLKTCK, a 512 KiB stack and a default library path of `/LIB`. Startup
  fails if hardware entropy is unavailable. Native programs retain their
  16 KiB stacks and the bundled `.PIE` interpreter at `/BIN/LD.SO`.
* Private file mappings are eager snapshots of up to 256 MiB. The loader
  can overlay an existing private region with MAP_FIXED. File replacement
  stages the new contents before swapping page entries. This costs temporary
  memory and large reads can pause the desktop. Anonymous PROT_NONE
  reservations, subrange protection and read-only ELF RELRO are supported.
  Fixed overlays cannot replace Aurora surfaces, the stack or executable
  image. The mapping table permits 768 entries for GNU programs and 64 for
  native applications.
* The x86-64 SYSCALL path includes limited openat, fstat, pread64, writev,
  brk, getrandom, readlink of /proc/self/exe, prlimit64, pipe2 and fcntl
  descriptor flags. Individual reads and writes remain bounded at 4096 bytes.
  Unknown Linux calls return ENOSYS. Native programs use INT 0x80.
* The scheduler switches the FS base with each thread. A restricted clone
  implementation supports glibc's pthread flag set and up to four workers
  sharing an address space and descriptors. Process-local futex waits and
  wakes support joins, including clearing the child TID on exit. Timed
  futexes, other clone modes, full signal semantics and general Linux process
  control are incomplete. The leader's exit terminates the group.
* More Linux IPC, event and file services, process isolation, a display
  backend for GTK and Aurora, input, fonts and Linux socket compatibility
  are still needed. Use trusted local programs only.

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

The standalone echOS module API (`module_open`, `module_function` and
`module_close`) still targets trusted freestanding objects smaller than
2 MiB with SysV hash tables and relative relocations. Its scope excludes
dependencies, TLS and constructors. Fractal uses this API to render shared
surface rows through MANDEL.SO. Its cooperative fibers run on caller-owned
stacks, share a thread and can block one another. The GNU path uses the
Linux linker and separately scheduled workers described above.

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

## Graphical startup experiment

Run `make test-firefox-window` with the same FIREFOX_ELF setting to
build a separate 512 MiB filesystem with application.ini, platform.ini
and both omni.ja archives. The probe types `firefox --window` into Aurora
Terminal and requests about:blank. Firefox ESR 153.8 now exits with status 1
and reports `no DISPLAY environment variable specified`. The test fails
immediately on this diagnostic and still requires a Firefox window registered
with Aurora to pass. See `build/firefox-run/window.log`.

The Linux ABI provides bounded AF_UNIX SOCK_SEQPACKET pairs, single-buffer
recvmsg with sender credentials, nonblocking wakeup pipes, and poll/ppoll
for pipes and packet pairs. Signal masks in ppoll are unsupported. Packet
operations that would block with worker threads return EAGAIN. The runtime
probe checks these IPC primitives and the glibc identity and security
auxiliary vector entries.

GTK still needs a display backend connected to Aurora. Setting DISPLAY
alone cannot provide an X server. A Wayland implementation would also need
Unix stream transport, descriptor passing and shared buffers, plus an Aurora
bridge for presentation, input and window lifetime.
