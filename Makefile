# EchOS — build system
#
# Milestone 1 + 2: freestanding x86_64 kernel, Limine bootloader, hybrid
# BIOS/UEFI ISO, QEMU run and automated boot test.
#
# Requirements (see README.md):
#   - an x86_64 ELF GCC cross-compiler (x86_64-elf-gcc)  OR  a host gcc that
#     can target x86_64 (used in freestanding mode; the kernel never links
#     against the host libc)
#   - GNU make, curl, tar, cc
#   - xorriso and qemu-system-x86_64 (run `make toolchain` to check)
#
# The host toolchain prefix can be overridden:
#   make ECHOS_TOOLS=/opt/echos-tools

ECHOS_VERSION  := 0.1
HOST_CC        ?= cc
LIMINE_VERSION := 12.11.2
ECHOS_TOOLS    ?= $(HOME)/.echos-tools

CROSS     ?= x86_64-elf-
CROSS_GCC := $(shell command -v $(CROSS)gcc 2>/dev/null)

ifeq ($(CROSS_GCC),)
  CC              := gcc
  KERNEL_CROSS    := no
else
  CC              := $(CROSS)gcc
  KERNEL_CROSS    := yes
endif

GCC_INCLUDE := $(shell $(CC) -print-file-name=include)
LIBGCC      := $(shell $(CC) -print-libgcc-file-name)

BUILD_DIR := build
OBJ_DIR   := $(BUILD_DIR)/obj
KERNEL    := $(BUILD_DIR)/echos.elf
ISO       := $(BUILD_DIR)/echos.iso

C_SOURCES   := $(shell find kernel -name '*.c' 2>/dev/null)
ASM_SOURCES := $(shell find kernel -name '*.S' 2>/dev/null)

OBJECTS := $(patsubst %.c,$(OBJ_DIR)/%.o,$(C_SOURCES)) \
           $(patsubst %.S,$(OBJ_DIR)/%.o,$(ASM_SOURCES))

CFLAGS := -std=c17 -O2 -g -Wall -Wextra \
          -ffreestanding -fno-stack-protector -fno-pic -fno-pie \
          -mno-red-zone -mcmodel=kernel -mgeneral-regs-only \
          -fno-asynchronous-unwind-tables -fno-unwind-tables \
          -nostdinc -isystem $(GCC_INCLUDE) \
          -Iinclude -Ikernel/include -Ikernel/gfx

ASFLAGS := -ffreestanding -fno-pic -fno-pie -mcmodel=kernel \
           -fno-asynchronous-unwind-tables -Iinclude -Ikernel/include

LDFLAGS := -nostdlib -no-pie \
           -Wl,--build-id=none \
           -Wl,-z,max-page-size=0x1000 \
           -Wl,-T,linker/x86_64.ld

# Rootless toolchain prefix (scripts/bootstrap-toolchain.sh) is searched
# before the system paths, so a local prefix works without sudo.
export PATH := $(ECHOS_TOOLS)/usr/bin:$(ECHOS_TOOLS)/bin:$(PATH)
export LD_LIBRARY_PATH := $(ECHOS_TOOLS)/usr/lib/x86_64-linux-gnu:$(ECHOS_TOOLS)/lib/x86_64-linux-gnu:$(LD_LIBRARY_PATH)

.PHONY: all kernel user iso iso-bios iso-uefi run run-bios run-uefi test test-exceptions test-input test-shell testdisk test-storage test-persist test-signals test-jobs test-process-control test-desktop test-gfx test-gfx-stress test-surface test-damage measure-latency test-latency test-network tools toolchain clean help release

all: iso

help:
	@echo "EchOS build targets:"
	@echo "  make toolchain   check/announce the toolchain in use"
	@echo "  make tools       download and unpack Limine $(LIMINE_VERSION)"
	@echo "  make kernel      compile and link build/echos.elf"
	@echo "  make iso         build the hybrid BIOS/UEFI ISO"
	@echo "  make live-iso    build echOS Live with the desktop and browser"
	@echo "  make package-live  refresh the Live ISO, VMware ZIP and hashes in downloads/"
	@echo "  make test-live-package  check downloads and boot them in QEMU"
	@echo "  make test-web    exercise the browser on BIOS and UEFI with a local TLS site"
	@echo "  make test-web-unit  test URL resolution and UTC formatting on the host"
	@echo "  make iso-bios    build the ISO and boot-test it on BIOS"
	@echo "  make iso-uefi    build the ISO and boot-test it on UEFI"
	@echo "  make run         boot the ISO in QEMU (BIOS, graphical)"
	@echo "  make run-uefi    boot the ISO in QEMU (UEFI/OVMF, graphical)"
	@echo "  make test        headless BIOS + UEFI boot tests, memory, heap, ACPI, PCI and tick checks"
	@echo "  make test-exceptions  boot the deliberate fault entries (page fault, vector 48)"
	@echo "  make test-input  inject PS/2 keyboard and mouse events through QEMU's monitor"
	@echo "  make user        build the native user programs (build/user/bin/*.ELF)"
	@echo "  make testdisk    build the 64 MiB FAT32 disk image used by the tests"
	@echo "  make test-storage  run STORAGETEST and APPENDTEST in a live shell"
	@echo "  make test-persist  write, power off QEMU, reboot the same disk, verify"
	@echo "  make test-signals  signals, process groups, sessions and the terminal"
	@echo "  make test-jobs     shell job control: & jobs fg bg ^Z ^C, pipelines"
	@echo "  make test-process-control  both of the above"
	@echo "  make test-desktop  boot the desktop, inject mouse/keyboard, check screendumps"
	@echo "  make test-gfx      boot the user-space graphics session and check it"
	@echo "  make test-gfx-stress  run the native stress client in a real graphics session"
	@echo "  make test-surface  check rounded shapes, text and wallpaper repaints"
	@echo "  make test-damage   host unit tests for the compositor's damage policy"
	@echo "  make test-latency  host unit tests for the input-latency histograms"
	@echo "  make measure-latency  report input-to-frame latency under the stress client"
	@echo "  make clean       remove build output"

toolchain:
	@echo "compiler     : $(CC)$$( [ '$(KERNEL_CROSS)' = yes ] || echo '  (host gcc, freestanding mode)' )"
	@$(CC) --version | head -n 1
	@echo "libgcc       : $(LIBGCC)"
	@echo "xorriso      : $$(command -v xorriso || echo 'MISSING — run scripts/bootstrap-toolchain.sh')"
	@echo "qemu         : $$(command -v qemu-system-x86_64 || echo 'MISSING — run scripts/bootstrap-toolchain.sh')"
	@echo "tool prefix  : $(ECHOS_TOOLS)"

tools:
	@scripts/fetch-limine.sh

kernel: $(KERNEL)

$(KERNEL): $(OBJECTS) linker/x86_64.ld
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS) $(LIBGCC)
	@echo "linked $@"

$(OBJ_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(OBJ_DIR)/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) -x assembler-with-cpp -c $< -o $@

.PHONY: live-iso
live-iso: kernel tools
	@scripts/mk-testdisk.sh live
	@scripts/mkiso.sh live

.PHONY: package-live
package-live: live-iso
	@python3 scripts/package-live.py

iso: kernel tools
	@scripts/mkiso.sh

iso-bios: iso
	@scripts/boot-test.sh bios

iso-uefi: iso
	@scripts/boot-test.sh uefi

run: iso
	@scripts/run-qemu.sh bios

run-bios: run

run-uefi: iso
	@scripts/run-qemu.sh uefi

# The user programs are separate freestanding ELF64 images built with the host
# toolchain and checked with readelf; the disk image needs them, so building
# the test disk builds them first.
user:
	@scripts/build-user.sh

testdisk: user
	@scripts/mk-testdisk.sh

test: iso testdisk
	@scripts/test-boot.sh
	@scripts/test-exceptions.sh
	@scripts/test-input.sh
	@scripts/test-shell.sh
	@scripts/test-signals.sh
	@scripts/test-jobs.sh

test-exceptions: iso
	@scripts/test-exceptions.sh

test-input: iso
	@scripts/test-input.sh

test-shell: iso testdisk
	@scripts/test-shell.sh

# The writable-storage regression programs, driven through the live shell.
test-storage: iso testdisk
	@scripts/test-storage.sh

# Full QEMU power-cycle: write, quit, boot the same image again, verify.
test-persist: iso testdisk
	@scripts/test-persist.sh

# Milestone 18: the process-control subsystem, driven through a live shell.
test-signals: iso testdisk
	@scripts/test-signals.sh

test-jobs: iso testdisk
	@scripts/test-jobs.sh

test-process-control: test-signals test-jobs

# Milestone 19: the desktop compositor, driven with real input and checked
# against QEMU screendumps pixel by pixel.
test-desktop: iso
	@scripts/test-desktop.sh

test-network: iso testdisk
	@scripts/test-network.sh

# Milestone 20: the ring 3 graphics server, the user-space desktop shell and
# three statute GUI applications, driven through the QEMU monitor and checked
# against real screendumps.
test-gfx: iso testdisk
	@scripts/test-gfx.sh

# Project AURORA: the native multi-window stress application, started inside
# the real desktop session (no stub) and driven through the QEMU monitor.
test-gfx-stress: iso testdisk
	@scripts/test-gfx-stress.sh

# Project AURORA: input-to-frame latency, measured in whole 10 ms PIT ticks
# while the animating stress client is repainting four windows.
measure-latency: iso testdisk
	@scripts/measure-latency.sh

# The damage policy is pure rectangle arithmetic, so it is tested on the
# host: same source file the compositor links, no emulator needed.
test-damage:
	@mkdir -p $(BUILD_DIR)
	$(HOST_CC) -std=c17 -O2 -Wall -Wextra -Iuser/include -Iinclude \
		tests/unit/test_damage.c user/lib/damage.c user/lib/surface.c \
		-o $(BUILD_DIR)/test-damage
	@$(BUILD_DIR)/test-damage

test-surface:
	@mkdir -p $(BUILD_DIR)
	$(HOST_CC) -std=c17 -O2 -Wall -Wextra -Iuser/include -Iinclude \
		tests/unit/test_surface.c user/lib/wallpaper.c user/lib/surface.c \
		user/lib/type.c user/lib/ui-font.S -o $(BUILD_DIR)/test-surface
	@$(BUILD_DIR)/test-surface

# The latency histograms are pure arithmetic as well, and the same file the
# graphics server links is compiled here.
test-latency:
	@mkdir -p $(BUILD_DIR)
	$(HOST_CC) -std=c17 -O2 -Wall -Wextra -Iuser/include -Iinclude \
		tests/unit/test_latency.c user/lib/latency.c \
		-o $(BUILD_DIR)/test-latency
	@$(BUILD_DIR)/test-latency

release: iso testdisk
	@scripts/mk-release.sh

clean:
	rm -rf $(BUILD_DIR)

-include $(shell find $(BUILD_DIR) -name '*.d' 2>/dev/null)

# Isolate the optional binary fixtures from all distributable kernels.
ifeq ($(BUILD_DIR),build/firefox-test)
$(OBJ_DIR)/kernel/proc/elf_test.o: CFLAGS += -DECHOS_FIREFOX_TEST
$(OBJ_DIR)/kernel/proc/elf_test.o: $(BUILD_DIR)/firefox $(BUILD_DIR)/ld.so
endif

.PHONY: test-web
test-web: kernel tools test-web-unit
	@python3 scripts/test-web.py

.PHONY: test-web-unit
.PHONY: test-calculator
test-calculator:
	@mkdir -p $(BUILD_DIR)
	@$(HOST_CC) -std=c17 -O2 -ffunction-sections -fdata-sections -Derrno=echos_test_errno \
		-Iuser/include -Iinclude tests/unit/test_calculator.c \
		-Wl,--gc-sections -o $(BUILD_DIR)/test-calculator
	@$(BUILD_DIR)/test-calculator

test-web-unit:
	@mkdir -p $(BUILD_DIR)
	$(HOST_CC) -std=c17 -O2 -Wall -Wextra -fno-builtin -Iuser/include -Iinclude \
		tests/unit/test_web.c user/runtime/string.c -o $(BUILD_DIR)/test-web-unit
	@$(BUILD_DIR)/test-web-unit

.PHONY: test-live-package
test-live-package:
	@python3 scripts/test-live-package.py

# Optional, local only. Distribution images must never depend on these files.
FIREFOX_ELF ?= /usr/lib/firefox-esr/firefox-esr
.PHONY: firefox-iso test-firefox-runtime
firefox-iso: kernel tools
	@test -f "$(FIREFOX_ELF)" || { echo 'Set FIREFOX_ELF to the actual Firefox ESR executable'; exit 1; }
	@mkdir -p build/firefox-run
	@ECHOS_DISK_MIB=$(if $(filter 1,$(FIREFOX_GUI)),512,256) scripts/mk-testdisk.sh firefox-run
	@FIREFOX_GUI="$(FIREFOX_GUI)" python3 scripts/install-firefox.py "$(FIREFOX_ELF)"
	@scripts/mkiso.sh firefox-desktop

test-firefox-runtime: firefox-iso
	@$(HOST_CC) -std=c17 -Wall -Wextra -O2 -fPIE -pie -pthread tests/firefox-runtime.c -ldl -o build/firefox-run/probe
	@mcopy -oi build/firefox-run/live.img build/firefox-run/probe ::BIN/PROBE.GNU
	@scripts/mkiso.sh firefox-run
	@python3 scripts/test-firefox-runtime.py

.PHONY: firefox-vmware
firefox-vmware: firefox-iso
	@python3 scripts/package-firefox.py

# Development probe. Requires a real window from the guest compositor.
.PHONY: test-firefox-window
test-firefox-window: export FIREFOX_GUI=1
test-firefox-window: firefox-iso
	@python3 -c 'import runpy; runpy.run_path("scripts/test-firefox-runtime.py")["boot"]("bios", True, True)'
