# inFlux build system
#
#   make            build build/influx.iso
#   make run        boot it in QEMU (BIOS), COM1 on this terminal, with disk.img as hard disk
#   make run-uefi   boot it in QEMU through OVMF
#   make run-disk       boot what has been installed on disk.img, without the CD
#   make run-disk-uefi  the same through OVMF
#   make debug      like `run`, but wait for GDB on localhost:1234
#   make clean      remove build output, but not disk.img
#   make distclean  also remove the downloaded Limine files
#
# Overridable: CROSS_COMPILE=x86_64-elf-  QEMU_EXTRA="-accel kvm"  OVMF=<path>  DISK=<path>
#              CPUS=<number of processors>  MACHINE=q35 (SATA instead of IDE)
#              USB=<path> (a USB stick)  NVME=<path> (an NVMe disk)
#              NIC=<what follows -nic in QEMU>, such as none
#              SOUND=<what follows -audiodev in QEMU, but no id>, such as none

.SUFFIXES:
.DELETE_ON_ERROR:
.DEFAULT_GOAL := all

# --- Toolchain ---------------------------------------------------------------

CROSS_COMPILE ?=
CC      := $(CROSS_COMPILE)gcc
LD      := $(CROSS_COMPILE)ld
AR      := $(CROSS_COMPILE)ar
STRIP   := $(CROSS_COMPILE)strip
NASM    := nasm
HOSTCC  := cc
XORRISO := xorriso
QEMU    := qemu-system-x86_64
OVMF    ?= /usr/share/ovmf/OVMF.fd
DISK    ?= disk.img
MACHINE ?= pc
CPUS    ?= 2
USB     ?=
NVME    ?=
NIC     ?= user,model=ne2k_pci
SOUND   ?=

# --- Pinned dependencies -----------------------------------------------------
# Fetched by commit hash, so the content is verified by git itself. The protocol
# commit is the one Limine v11.4.1 was built against.

LIMINE_URL      := https://github.com/limine-bootloader/limine.git
LIMINE_COMMIT   := 5be26a73d7b7b4d4477d18be94e1d16e615adf56
PROTOCOL_URL    := https://github.com/limine-bootloader/limine-protocol.git
PROTOCOL_COMMIT := 8d9a92abd953882aa9b08cdc002544b79d065925

LIMINE_DIR     := third_party/limine
PROTOCOL_DIR   := third_party/limine-protocol
LIMINE_STAMP   := third_party/.limine-$(LIMINE_COMMIT)
PROTOCOL_STAMP := third_party/.limine-protocol-$(PROTOCOL_COMMIT)

# --- Files -------------------------------------------------------------------

BUILD       := build
KERNEL      := $(BUILD)/influx.elf
ISO         := $(BUILD)/influx.iso
ISO_ROOT    := $(BUILD)/iso_root
LIMINE_TOOL := $(BUILD)/limine-tool
INITRAMFS   := $(BUILD)/initramfs.tar
LDSCRIPT    := src/arch/x86_64/linker.ld
USER_BUILD  := $(BUILD)/userland
ROOTFS      := $(BUILD)/rootfs

C_SRCS   := $(sort $(shell find src -name '*.c'))
ASM_SRCS := $(sort $(shell find src -name '*.asm'))
C_OBJS   := $(C_SRCS:%=$(BUILD)/%.o)
ASM_OBJS := $(ASM_SRCS:%=$(BUILD)/%.o)

# Every user/bin/<name>.c is a program, /bin/<name>, and so is every directory
# user/bin/<name>/ with C files. If there is a <name>.asm it is linked in. User programs share
# the kernel's freestanding code for strings, formatting and Unicode, and the font of the terminal.
USER_PROGRAMS := $(sort $(patsubst user/bin/%.c,%,$(wildcard user/bin/*.c)) \
	$(patsubst user/bin/%/,%,$(dir $(wildcard user/bin/*/*.c))))
USER_BIN_OBJS := $(patsubst %,$(USER_BUILD)/%.o,$(wildcard user/bin/*.c user/bin/*/*.c))
USER_LIB_SRCS := $(wildcard user/lib/*.c user/lib/*.asm) \
	src/lib/string.c src/lib/format.c src/lib/unicode.c src/drivers/font.c
USER_LIB_OBJS := $(USER_LIB_SRCS:%=$(USER_BUILD)/%.o)

# The library for programs with windows. It is an archive, so only what a program uses is linked in,
# which is nothing for most of them.
GUI_OBJS := $(patsubst %,$(USER_BUILD)/%.o,$(wildcard user/gui/*.c))
GUI_LIB  := $(USER_BUILD)/gui.a

# The same for encrypted connections.
TLS_OBJS := $(patsubst %,$(USER_BUILD)/%.o,$(wildcard user/tls/*.c) src/lib/chacha20.c)
TLS_LIB  := $(USER_BUILD)/tls.a

# And for getting files from web servers, which uses the one above.
HTTP_OBJS := $(patsubst %,$(USER_BUILD)/%.o,$(wildcard user/http/*.c))
HTTP_LIB  := $(USER_BUILD)/http.a

# And for drawing with GL.
GL_OBJS := $(patsubst %,$(USER_BUILD)/%.o,$(wildcard user/gl/*.c))
GL_LIB  := $(USER_BUILD)/gl.a

# And for reading pictures from files.
PICTURE_OBJS := $(patsubst %,$(USER_BUILD)/%.o,$(wildcard user/picture/*.c))
PICTURE_LIB  := $(USER_BUILD)/picture.a

# And for running JavaScript.
JAVASCRIPT_OBJS := $(patsubst %,$(USER_BUILD)/%.o,$(wildcard user/javascript/*.c))
JAVASCRIPT_LIB  := $(USER_BUILD)/javascript.a

# And for compressed data, which the ones for pictures and web servers use.
INFLATE_OBJS := $(patsubst %,$(USER_BUILD)/%.o,$(wildcard user/inflate/*.c))
INFLATE_LIB  := $(USER_BUILD)/inflate.a

# In the order in which they need each other.
USER_LIBS := $(GUI_LIB) $(JAVASCRIPT_LIB) $(PICTURE_LIB) $(GL_LIB) $(HTTP_LIB) $(TLS_LIB) \
	$(INFLATE_LIB)

USER_BINARIES := $(USER_PROGRAMS:%=$(USER_BUILD)/bin/%)

# What is built from all files in a directory also depends on the directory itself, as its
# timestamp changes when a file is deleted.
SRC_DIRS        := $(shell find src -type d)
USER_DIRS       := $(shell find user -type d)
INITRAMFS_FILES := $(shell find initramfs)

# --- Flags -------------------------------------------------------------------

COMMON_CFLAGS := \
	-std=gnu11 -O2 -g -Wall -Wextra -Wshadow -Wstrict-prototypes \
	-ffreestanding -nostdinc -fno-builtin \
	-fno-stack-protector -fno-pic -fno-pie -fno-lto \
	-fno-omit-frame-pointer -fno-optimize-sibling-calls \
	-fno-asynchronous-unwind-tables -fcf-protection=none \
	-m64 -march=x86-64

# The kernel leaves the registers for floating-point numbers alone, as they belong to the programs.
CFLAGS      := $(COMMON_CFLAGS) -mcmodel=kernel -mno-red-zone \
	-mno-80387 -mno-mmx -mno-sse -mno-sse2
# Web pages can ask for sizes whose sums are too large. With -fwrapv that has a defined result. There
# is no errno that a square root could set.
USER_CFLAGS := $(COMMON_CFLAGS) -fwrapv -fno-math-errno

# -nostdinc drops the compiler's own freestanding headers (stdint.h, stdarg.h,
# ...) too, so that directory alone is added back.
CPPFLAGS := \
	-Isrc -isystem $(PROTOCOL_DIR)/include \
	-isystem $(shell $(CC) -print-file-name=include) \
	-MMD -MP

NASMFLAGS := -f elf64 -g -F dwarf
LDFLAGS   := -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 --build-id=none

# The machine "pc" has an IDE controller, where the hard disk is hda in inFlux, and the CD hdc. With
# "q35" it is one for SATA, and they are sda and sdc. FAT32 keeps times as local time, so the clock
# has to show that. There always is a USB controller, so that devices can be added while it runs.
# The tablet is a mouse that knows where it is, so the pointer can leave the window of QEMU. The
# network card is an NE2000, behind a router that QEMU simulates, so no rights are needed for it.
# There is a sound card as well, and unless told otherwise, QEMU finds out by itself how to play that.
QEMUFLAGS := -M $(MACHINE) -smp $(CPUS) -m 256M -serial stdio \
	-drive file=$(DISK),format=raw,if=ide,index=0,media=disk -rtc base=localtime \
	-device qemu-xhci -device usb-tablet -nic $(NIC) -device intel-hda
ifeq ($(SOUND),)
QEMUFLAGS += -device hda-output
else
QEMUFLAGS += -audiodev $(SOUND),id=sound -device hda-output,audiodev=sound
endif
ifneq ($(USB),)
QEMUFLAGS += -drive file=$(USB),format=raw,if=none,id=stick \
	-device usb-storage,drive=stick,id=stick,removable=on
endif
ifneq ($(NVME),)
QEMUFLAGS += -drive file=$(NVME),format=raw,if=none,id=flash \
	-device nvme,drive=flash,serial=influx
endif
QEMU_CD    := -cdrom $(ISO) -boot d
QEMU_EXTRA ?=

# --- Kernel ------------------------------------------------------------------

.PHONY: all
all: $(ISO)

$(KERNEL): $(C_OBJS) $(ASM_OBJS) $(LDSCRIPT) $(SRC_DIRS)
	$(LD) $(LDFLAGS) -T $(LDSCRIPT) $(C_OBJS) $(ASM_OBJS) -o $@

$(BUILD)/%.c.o: %.c Makefile $(PROTOCOL_STAMP)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(CPPFLAGS) -c $< -o $@

$(BUILD)/%.asm.o: %.asm Makefile
	@mkdir -p $(@D)
	$(NASM) $(NASMFLAGS) $< -o $@

-include $(C_OBJS:.o=.d)

# --- User programs -----------------------------------------------------------

$(USER_BUILD)/%.c.o: %.c Makefile $(PROTOCOL_STAMP)
	@mkdir -p $(@D)
	$(CC) $(USER_CFLAGS) -Iuser/include $(CPPFLAGS) -c $< -o $@

$(USER_BUILD)/%.asm.o: %.asm Makefile
	@mkdir -p $(@D)
	$(NASM) $(NASMFLAGS) $< -o $@

# The part of Limine that a BIOS starts from a hard disk only comes as a C array.
$(USER_BUILD)/user/bin/install.c.o: $(LIMINE_STAMP)
$(USER_BUILD)/user/bin/install.c.o: USER_CFLAGS += -isystem $(LIMINE_DIR)

# This has a script in it.
$(USER_BUILD)/user/bin/browser/library.c.o: user/bin/browser/library.js

.SECONDEXPANSION:
$(USER_BINARIES): $(USER_BUILD)/bin/%: \
		$$(addprefix $(USER_BUILD)/,$$(addsuffix .o,$$(wildcard \
			user/bin/$$*.c user/bin/$$*.asm user/bin/$$*/*.c))) \
		$(USER_LIB_OBJS) $(USER_LIBS) user/linker.ld $(USER_DIRS)
	@mkdir -p $(@D)
	$(LD) $(LDFLAGS) -T user/linker.ld $(filter %.o,$^) $(USER_LIBS) -o $@

$(GUI_LIB): $(GUI_OBJS) user/gui
	rm -f $@
	$(AR) rcs $@ $(GUI_OBJS)

$(JAVASCRIPT_LIB): $(JAVASCRIPT_OBJS) user/javascript
	rm -f $@
	$(AR) rcs $@ $(JAVASCRIPT_OBJS)

$(PICTURE_LIB): $(PICTURE_OBJS) user/picture
	rm -f $@
	$(AR) rcs $@ $(PICTURE_OBJS)

$(GL_LIB): $(GL_OBJS) user/gl
	rm -f $@
	$(AR) rcs $@ $(GL_OBJS)

$(TLS_LIB): $(TLS_OBJS) user/tls
	rm -f $@
	$(AR) rcs $@ $(TLS_OBJS)

$(HTTP_LIB): $(HTTP_OBJS) user/http
	rm -f $@
	$(AR) rcs $@ $(HTTP_OBJS)

$(INFLATE_LIB): $(INFLATE_OBJS) user/inflate
	rm -f $@
	$(AR) rcs $@ $(INFLATE_OBJS)

-include $(USER_BIN_OBJS:.o=.d) $(filter %.c.d,$(USER_LIB_OBJS:.o=.d)) \
	$(GUI_OBJS:.o=.d) $(PICTURE_OBJS:.o=.d) $(GL_OBJS:.o=.d) $(TLS_OBJS:.o=.d) $(HTTP_OBJS:.o=.d) \
	$(INFLATE_OBJS:.o=.d) $(JAVASCRIPT_OBJS:.o=.d)

# --- Limine ------------------------------------------------------------------

# $(call fetch,url,commit,directory)
define fetch
	rm -rf $(3)
	mkdir -p $(3)
	git -C $(3) init -q
	git -C $(3) fetch -q --depth=1 $(1) $(2)
	git -C $(3) -c advice.detachedHead=false checkout -q $(2)
	rm -rf $(3)/.git
	touch $@
endef

$(LIMINE_STAMP):
	$(call fetch,$(LIMINE_URL),$(LIMINE_COMMIT),$(LIMINE_DIR))

$(PROTOCOL_STAMP):
	$(call fetch,$(PROTOCOL_URL),$(PROTOCOL_COMMIT),$(PROTOCOL_DIR))

$(LIMINE_TOOL): $(LIMINE_STAMP)
	@mkdir -p $(@D)
	$(HOSTCC) -O2 -std=c99 $(LIMINE_DIR)/limine.c -o $@

# --- Initial files -----------------------------------------------------------

# The root directory consists of everything below initramfs/, plus the programs in /bin, and what the
# installer needs in /boot to make a disk start inFlux: the kernel and the boot loader.
# Owners, timestamps and order are fixed so that the same files always give the same archive.
$(INITRAMFS): $(INITRAMFS_FILES) $(USER_BINARIES) $(KERNEL) $(LIMINE_STAMP) Makefile
	rm -rf $(ROOTFS)
	mkdir -p $(ROOTFS)/bin $(ROOTFS)/home $(ROOTFS)/mnt $(ROOTFS)/tmp
	cp -r initramfs/. $(ROOTFS)/
	cp $(KERNEL) $(ROOTFS)/boot/
	cp $(LIMINE_DIR)/limine-bios.sys $(LIMINE_DIR)/BOOTX64.EFI $(ROOTFS)/boot/limine/
	for program in $(USER_PROGRAMS); do \
		$(STRIP) -o $(ROOTFS)/bin/$$program $(USER_BUILD)/bin/$$program || exit 1; \
	done
	tar --format=ustar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner \
		-C $(ROOTFS) -cf $@ .

# --- ISO image ---------------------------------------------------------------

$(ISO): $(KERNEL) $(INITRAMFS) limine.conf $(LIMINE_STAMP) $(LIMINE_TOOL)
	rm -rf $(ISO_ROOT)
	mkdir -p $(ISO_ROOT)/boot/limine $(ISO_ROOT)/EFI/BOOT
	cp $(KERNEL) $(INITRAMFS) $(ISO_ROOT)/boot/
	cp limine.conf $(LIMINE_DIR)/limine-bios.sys $(LIMINE_DIR)/limine-bios-cd.bin \
		$(LIMINE_DIR)/limine-uefi-cd.bin $(ISO_ROOT)/boot/limine/
	cp $(LIMINE_DIR)/BOOTX64.EFI $(ISO_ROOT)/EFI/BOOT/
	$(XORRISO) -report_about WARNING -as mkisofs -R -r -J \
		-b boot/limine/limine-bios-cd.bin \
		-no-emul-boot -boot-load-size 4 -boot-info-table \
		-hfsplus -apm-block-size 2048 \
		--efi-boot boot/limine/limine-uefi-cd.bin \
		-efi-boot-part --efi-boot-image --protective-msdos-label \
		$(ISO_ROOT) -o $@
	$(LIMINE_TOOL) bios-install $@

# --- Running -----------------------------------------------------------------

# Empty FAT32 disks to keep files on. The files only take up as much space as is used of them.
# mkfs.vfat can be in a directory that is not in the PATH of ordinary users.
$(sort $(DISK) $(USB) $(NVME)):
	PATH="$$PATH:/usr/sbin:/sbin" mkfs.vfat -F 32 -n INFLUX -C $@ 524288

.PHONY: run run-uefi run-disk run-disk-uefi debug
run: $(ISO) | $(DISK) $(USB) $(NVME)
	$(QEMU) $(QEMUFLAGS) $(QEMU_CD) $(QEMU_EXTRA)

run-uefi: $(ISO) | $(DISK) $(USB) $(NVME)
	$(QEMU) $(QEMUFLAGS) $(QEMU_CD) -bios $(OVMF) $(QEMU_EXTRA)

# These start what is on the disk, so it does not matter whether the image is up to date.
run-disk: | $(DISK) $(USB) $(NVME)
	$(QEMU) $(QEMUFLAGS) $(QEMU_EXTRA)

run-disk-uefi: | $(DISK) $(USB) $(NVME)
	$(QEMU) $(QEMUFLAGS) -bios $(OVMF) $(QEMU_EXTRA)

debug: $(ISO) | $(DISK) $(USB) $(NVME)
	@echo "Attach with: gdb $(KERNEL) -ex 'target remote :1234'"
	$(QEMU) $(QEMUFLAGS) $(QEMU_CD) -no-reboot -s -S $(QEMU_EXTRA)

# --- Cleaning ----------------------------------------------------------------

.PHONY: clean distclean
clean:
	rm -rf $(BUILD)

distclean: clean
	rm -rf third_party
