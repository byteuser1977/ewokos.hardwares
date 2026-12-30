# Apple M4 (MacBook Pro) UEFI loader / bootstrap initramfs / build.
#
# Toolchain: aarch64-none-elf-gcc in PATH.
#   loader    -> BOOTAA64.EFI (reads \EFI\EWOKOS\KERNEL.BIN + INITRAMFS.IMG)
#   kernel    -> KERNEL.BIN
#   initramfs -> INITRAMFS.IMG (minimal bootstrap that mounts the NVMe rootfs)

CC = aarch64-none-elf-gcc
LD = aarch64-none-elf-ld

LOADER_CFLAGS = -ffreestanding -fno-stack-protector -fno-stack-check \
	-fno-asynchronous-unwind-tables -fno-unwind-tables -fshort-wchar \
	-fPIE -fvisibility=hidden -mgeneral-regs-only -mstrict-align \
	-O2 -Wall -Wextra -I. -I../include
LOADER_LDFLAGS = -T linker.ld -e efi_main

KERNEL_INPUT ?= ../kernel/kernel.bin
SYSTEM_ROOT = ../system/build_aarch64
RAMFS_STAGING = build/initramfs
INITRAMFS_MB ?= 16
INITRAMFS_IMAGE = INITRAMFS.IMG

BOOTSTRAP_FILES = \
	$(SYSTEM_ROOT)/etc/kernel/kernel.conf \
	$(SYSTEM_ROOT)/etc/passwd $(SYSTEM_ROOT)/etc/group \
	$(SYSTEM_ROOT)/etc/init.ramfs.rd \
	$(SYSTEM_ROOT)/sbin/init $(SYSTEM_ROOT)/sbin/core \
	$(SYSTEM_ROOT)/sbin/vfsd $(SYSTEM_ROOT)/sbin/sdfsd \
	$(SYSTEM_ROOT)/sbin/switchroot $(SYSTEM_ROOT)/sbin/sessiond \
	$(SYSTEM_ROOT)/bin/ipcserv $(SYSTEM_ROOT)/bin/shell \
	$(SYSTEM_ROOT)/bin/login $(SYSTEM_ROOT)/bin/session \
	$(SYSTEM_ROOT)/bin/bgrun \
	$(SYSTEM_ROOT)/drivers/timerd $(SYSTEM_ROOT)/drivers/piped \
	$(SYSTEM_ROOT)/drivers/ramfsd $(SYSTEM_ROOT)/drivers/nulld \
	$(SYSTEM_ROOT)/drivers/macbookpro.m4/ttyd

.PHONY: all loader bundle kernel initramfs clean FORCE

all: bundle

loader: BOOTAA64.EFI

bundle: BOOTAA64.EFI KERNEL.BIN $(INITRAMFS_IMAGE)

kernel: KERNEL.BIN

initramfs: $(INITRAMFS_IMAGE)

BOOTAA64.EFI: loader.elf mkpefi.py
	python3 mkpefi.py loader.elf BOOTAA64.EFI 10

loader.elf: main.o linker.ld
	$(LD) main.o $(LOADER_LDFLAGS) -o $@

main.o: main.c efi.h ../include/apple_m4_platform.h
	$(CC) $(LOADER_CFLAGS) -c $< -o $@

KERNEL.BIN: FORCE
	@if [ ! -f "$(KERNEL_INPUT)" ]; then \
		echo "ERROR: missing $(KERNEL_INPUT) (build kernel first)"; exit 1; \
	fi
	cp -p "$(KERNEL_INPUT)" "$@"

$(INITRAMFS_IMAGE): FORCE
	@missing=0; for f in $(BOOTSTRAP_FILES); do \
		if [ ! -f "$$f" ]; then echo "ERROR: missing system output $$f"; missing=1; fi; \
	done; if [ $$missing -ne 0 ]; then \
		echo "       build the system first: make -C hardwares/apple/macbookpro.m4/system"; \
		exit 1; \
	fi
	@rm -rf "$(RAMFS_STAGING)"
	@mkdir -p "$(RAMFS_STAGING)/etc/kernel" "$(RAMFS_STAGING)/sbin" \
		"$(RAMFS_STAGING)/bin" "$(RAMFS_STAGING)/drivers/macbookpro.m4"
	@cp -p "$(SYSTEM_ROOT)/etc/kernel/kernel.conf" "$(RAMFS_STAGING)/etc/kernel/"
	@cp -p "$(SYSTEM_ROOT)/etc/passwd" "$(SYSTEM_ROOT)/etc/group" "$(RAMFS_STAGING)/etc/"
	@cp -p "$(SYSTEM_ROOT)/etc/init.ramfs.rd" "$(RAMFS_STAGING)/etc/init.ramfs.rd"
	@cp -p "$(SYSTEM_ROOT)/sbin/init" "$(SYSTEM_ROOT)/sbin/core" \
		"$(SYSTEM_ROOT)/sbin/vfsd" "$(SYSTEM_ROOT)/sbin/sdfsd" \
		"$(SYSTEM_ROOT)/sbin/switchroot" "$(SYSTEM_ROOT)/sbin/sessiond" \
		"$(RAMFS_STAGING)/sbin/"
	@cp -p "$(SYSTEM_ROOT)/bin/ipcserv" "$(SYSTEM_ROOT)/bin/shell" \
		"$(SYSTEM_ROOT)/bin/login" "$(SYSTEM_ROOT)/bin/session" \
		"$(SYSTEM_ROOT)/bin/bgrun" \
		"$(RAMFS_STAGING)/bin/"
	@cp -p "$(SYSTEM_ROOT)/drivers/timerd" "$(SYSTEM_ROOT)/drivers/piped" \
		"$(SYSTEM_ROOT)/drivers/ramfsd" "$(SYSTEM_ROOT)/drivers/nulld" \
		"$(RAMFS_STAGING)/drivers/"
	@cp -p "$(SYSTEM_ROOT)/drivers/macbookpro.m4/ttyd" "$(RAMFS_STAGING)/drivers/macbookpro.m4/"
	@dd if=/dev/zero of="$@" bs=1k count=$$(expr $(INITRAMFS_MB) \* 1024) 2>/dev/null
	@mke2fs -t ext3 -b 4096 -I 128 -J size=4 "$@" >/dev/null
	@cd "$(RAMFS_STAGING)" && find . -type f | e2cp -ap -G0 -O0 -d "$(abspath $@):$(empty)/"
	@echo "==== $(INITRAMFS_IMAGE) created from prebuilt kernel/system outputs (bootstrap) ===="

clean:
	rm -f *.o *.elf BOOTAA64.EFI KERNEL.BIN $(INITRAMFS_IMAGE)
	rm -rf build/initramfs

FORCE:
