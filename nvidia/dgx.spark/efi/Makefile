# DGX Spark (GB10) EFI boot bundle.
#
# Build kernel/ and system/ first:
#   make -C ../kernel
#   make -C ../system            (layers basic/network/gui/x/apps/gpu -> final)
#   make -C ../gpu NVSRC=...     (when system/ was built with WITH_GPU=0)
#   make -C ../efi dist
#
# SYSTEM_ROOT is the board-local final staging tree produced by the system
# Makefile's `final` target from system/build_$(ARCH)/$(HW)/rootfs.  The
# proprietary GB10 GSP firmware is not in the repo: place it in firmware/ or
# pass GSP_FW=<gsp_ga10x.bin>.
#
# Deploy to a FAT32 USB stick ESP (UEFI Boot Override):
#   EFI/BOOT/BOOTAA64.EFI   <- BOOTAA64.EFI
#   spark/KERNEL.BIN        <- kernel.bin
#   spark/INITRAMFS.IMG     <- initramfs.img
# The loader also accepts \KERNEL.BIN and \EFI\BOOT\KERNEL.BIN (+ the same
# for INITRAMFS.IMG).

EWOKOS_ROOT = $(abspath $(CURDIR)/../../../..)
KERNEL_INPUT = ../kernel/kernel.bin
SYSTEM_ROOT = ../system/build_aarch64
SYSTEM_TREE = ../system

RAMFS_STAGING = build/initramfs
INITRAMFS_IMAGE = initramfs.img
INITRAMFS_MB ?= 160
GSP_FW ?= $(CURDIR)/../firmware/gsp_ga10x.bin
KERNEL_IMAGE = kernel.bin

TASK_FILES ?=

INIT_RAMFS_SOURCE = $(SYSTEM_TREE)/etc/init.ramfs.rd

# Boot-essential baseline only (self-root RAMFS bring-up):
# init/core/vfsd/sdfsd/switchroot + serial rescue console + the core daemons
# started by init.ramfs.rd.
SYSTEM_FILES = \
	$(SYSTEM_ROOT)/etc/kernel/kernel.conf \
	$(SYSTEM_ROOT)/etc/passwd $(SYSTEM_ROOT)/etc/group \
	$(SYSTEM_ROOT)/etc/ssh_host_rsa_key.der \
	$(INIT_RAMFS_SOURCE) \
	$(SYSTEM_TREE)/etc/init.ramfs.bg.rd \
	$(SYSTEM_ROOT)/sbin/init $(SYSTEM_ROOT)/sbin/core \
	$(SYSTEM_ROOT)/sbin/vfsd $(SYSTEM_ROOT)/sbin/sdfsd \
	$(SYSTEM_ROOT)/sbin/switchroot $(SYSTEM_ROOT)/sbin/sessiond \
	$(SYSTEM_ROOT)/sbin/sshd $(SYSTEM_ROOT)/sbin/sftp-server \
	$(SYSTEM_ROOT)/bin/ipcserv $(SYSTEM_ROOT)/bin/shell \
	$(SYSTEM_ROOT)/bin/login $(SYSTEM_ROOT)/bin/session \
	$(SYSTEM_ROOT)/bin/bgrun \
	$(SYSTEM_ROOT)/bin/echo $(SYSTEM_ROOT)/bin/cat $(SYSTEM_ROOT)/bin/uname \
	$(SYSTEM_ROOT)/bin/netprobe $(SYSTEM_ROOT)/bin/boot-watchdog \
	$(SYSTEM_ROOT)/bin/boot-logd \
	$(SYSTEM_ROOT)/bin/nvmeprobe $(SYSTEM_ROOT)/bin/pciprobe \
	$(SYSTEM_ROOT)/bin/gpuprobe \
	$(SYSTEM_ROOT)/bin/gspboot \
	$(SYSTEM_ROOT)/bin/gpuinit \
	$(SYSTEM_ROOT)/bin/llm $(SYSTEM_ROOT)/bin/llm_server $(SYSTEM_ROOT)/bin/kllm $(SYSTEM_ROOT)/bin/llmchk $(SYSTEM_ROOT)/bin/kllmchk \
	$(SYSTEM_ROOT)/models/ops.cubin $(SYSTEM_ROOT)/models/kllm_ops.cubin \
	$(SYSTEM_ROOT)/bin/gputest \
	$(SYSTEM_ROOT)/bin/g2dcheck \
	$(SYSTEM_ROOT)/bin/g2dtest \
	$(SYSTEM_ROOT)/bin/gpudiag \
	$(SYSTEM_ROOT)/bin/pgltest \
	$(SYSTEM_ROOT)/bin/fsbench \
	$(SYSTEM_ROOT)/bin/memchk \
	$(SYSTEM_ROOT)/bin/nvbench \
	$(SYSTEM_ROOT)/bin/fatchk \
	$(SYSTEM_ROOT)/bin/ext4probe \
	$(SYSTEM_ROOT)/bin/hostchk \
	$(SYSTEM_ROOT)/bin/netchk \
	$(SYSTEM_ROOT)/bin/tempchk \
	$(SYSTEM_ROOT)/bin/nvmesmart \
	$(SYSTEM_ROOT)/bin/usbprobe \
	$(SYSTEM_ROOT)/bin/usbinit \
	$(SYSTEM_ROOT)/bin/btchk \
	$(SYSTEM_ROOT)/bin/randchk \
	$(SYSTEM_ROOT)/bin/zerchk \
	$(SYSTEM_ROOT)/bin/wdtchk \
	$(SYSTEM_ROOT)/bin/kmsgchk \
	$(SYSTEM_ROOT)/bin/clprobe \
	$(SYSTEM_ROOT)/bin/hdaprobe \
	$(SYSTEM_ROOT)/bin/hdachk \
	$(SYSTEM_ROOT)/bin/wavplayer \
	$(SYSTEM_ROOT)/bin/cltest $(SYSTEM_ROOT)/bin/clinfo \
	$(SYSTEM_ROOT)/bin/vector_add \
	$(SYSTEM_ROOT)/bin/saxpy $(SYSTEM_ROOT)/bin/matmul \
	$(SYSTEM_ROOT)/bin/freqchk \
	$(SYSTEM_ROOT)/bin/cpufreq \
	$(SYSTEM_ROOT)/bin/cpufreqd \
	$(SYSTEM_ROOT)/bin/powerchk \
	$(SYSTEM_ROOT)/bin/timechk \
	$(SYSTEM_ROOT)/bin/rtl8127probe \
	$(SYSTEM_ROOT)/bin/date \
	$(SYSTEM_ROOT)/bin/vkinfo $(SYSTEM_ROOT)/bin/vktest \
	$(SYSTEM_ROOT)/bin/fbshot \
	$(SYSTEM_ROOT)/drivers/dgx.spark/uartd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/fbdisplayd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/g2dd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/sdfat32fsd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/ext4fsd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/hdad \
	$(SYSTEM_ROOT)/drivers/dgx.spark/usbhostd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/usbfat32fsd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/wland \
	$(SYSTEM_ROOT)/drivers/dgx.spark/tempd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/rtcd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/powerd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/rngd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/zerod \
	$(SYSTEM_ROOT)/drivers/dgx.spark/fulld \
	$(SYSTEM_ROOT)/drivers/dgx.spark/watchdogd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/kmsgd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/ethd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/btusbd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/btd \
	$(SYSTEM_ROOT)/drivers/netd \
	$(SYSTEM_ROOT)/drivers/displaymand \
	$(SYSTEM_ROOT)/etc/wlan/network.json \
	$(SYSTEM_ROOT)/etc/x/x.json $(SYSTEM_ROOT)/etc/x/xinit.rd \
	$(SYSTEM_ROOT)/drivers/xserverd \
	$(SYSTEM_ROOT)/drivers/fontd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/hid_keybd \
	$(SYSTEM_ROOT)/drivers/dgx.spark/hid_moused \
	$(SYSTEM_ROOT)/bin/x/statusbar $(SYSTEM_ROOT)/bin/x/xlauncher \
	$(SYSTEM_ROOT)/bin/x/xsession \
	$(SYSTEM_ROOT)/sbin/x/xim_none $(SYSTEM_ROOT)/sbin/x/xmouse \
	$(SYSTEM_ROOT)/sbin/x/xwm/misa \
	$(SYSTEM_ROOT)/apps/xterm/xterm \
	$(SYSTEM_ROOT)/apps/xfinder/xfinder \
	$(SYSTEM_ROOT)/apps/xapps/xapps \
	$(SYSTEM_ROOT)/apps/setup/setup \
	$(SYSTEM_ROOT)/apps/utils/xcores/xcores \
	$(SYSTEM_ROOT)/apps/sysmonitor/sysmonitor \
	$(SYSTEM_ROOT)/usr/x/themes/misa/x/theme.json \
	$(SYSTEM_ROOT)/usr/x/xwm/misa/theme.json \
	$(SYSTEM_ROOT)/usr/x/xlauncher/xlauncher.json \
	$(SYSTEM_ROOT)/usr/system/fonts.json \
	$(SYSTEM_ROOT)/usr/system/icons/xlogo.png \
	$(SYSTEM_ROOT)/usr/system/images/wallpapers/wallpaper1.png \
	$(SYSTEM_ROOT)/apps/opengl/tuner/tuner \
	$(SYSTEM_ROOT)/apps/opengl/cube/cube \
	$(SYSTEM_ROOT)/apps/vulkan/vktuner/vktuner \
	$(SYSTEM_ROOT)/apps/vulkan/vkteapot/vkteapot \
	$(SYSTEM_ROOT)/apps/vulkan/vkmatrix/vkmatrix \
	../../../../projects/usr/system/fonts/Hack-Regular.ttf \
	$(SYSTEM_ROOT)/usr/lib/firmware/mediatek/mt7925/WIFI_MT7925_PATCH_MCU_1_1_hdr.bin \
	$(SYSTEM_ROOT)/usr/lib/firmware/mediatek/mt7925/WIFI_RAM_CODE_MT7925_1_1.bin \
	$(SYSTEM_ROOT)/usr/lib/firmware/mediatek/mt7925/BT_RAM_CODE_MT7925_1_1_hdr.bin \
	$(SYSTEM_ROOT)/drivers/timerd $(SYSTEM_ROOT)/drivers/timed $(SYSTEM_ROOT)/drivers/piped \
	$(SYSTEM_ROOT)/drivers/ramfsd $(SYSTEM_ROOT)/drivers/nulld \
	$(SYSTEM_ROOT)/drivers/logd

DEBUG_TOOLS ?=
WITH_DEBUG_TOOLS ?= 1
FULL_DEBUG_TOOLS = sysinfo svcinfo devcmd ps top dump elfinfo mmio \
	cat ls echo grep find head more wc df mount \
	uname pwd rm mkdir cp chmod kill killall sleep date clear vi md5sum test reboot
ifeq ($(WITH_DEBUG_TOOLS),1)
ENGINE_DEBUG_TOOLS = $(FULL_DEBUG_TOOLS) $(DEBUG_TOOLS)
else
ENGINE_DEBUG_TOOLS = $(DEBUG_TOOLS)
endif
SYSTEM_FILES += $(addprefix $(SYSTEM_ROOT)/bin/,$(ENGINE_DEBUG_TOOLS))

CC = aarch64-none-elf-gcc
LD = aarch64-none-elf-ld

LOADER_ELF = boot.elf
LOADER_EFI = BOOTAA64.EFI
LOADER_OBJ = main.o

LOADER_CFLAGS = -ffreestanding -fno-stack-protector -fno-stack-check \
	-fno-asynchronous-unwind-tables -fno-unwind-tables \
	-fPIE -fvisibility=hidden -mgeneral-regs-only -mstrict-align \
	-O2 -Wall -Wextra -I.
LOADER_LDFLAGS = -T linker.ld -e efi_main

.PHONY: all efi kernel initramfs dist clean FORCE

all: $(LOADER_EFI) $(KERNEL_IMAGE) $(INITRAMFS_IMAGE)

efi: $(LOADER_EFI)
kernel: $(KERNEL_IMAGE)
initramfs: $(INITRAMFS_IMAGE)

$(KERNEL_IMAGE): FORCE
	@if [ ! -f "$(KERNEL_INPUT)" ]; then \
		echo "ERROR: missing $(KERNEL_INPUT)"; \
		echo "       build the kernel first: make -C ../kernel"; \
		exit 1; \
	fi
	cp -p "$(KERNEL_INPUT)" "$@"

$(INITRAMFS_IMAGE): FORCE
	@if [ ! -f "$(GSP_FW)" ]; then \
		echo "ERROR: missing GB10 GSP firmware $(GSP_FW) (pass GSP_FW=<gsp_ga10x.bin>)"; exit 1; \
	fi
	@missing=0; for f in $(SYSTEM_FILES); do \
		if [ ! -f "$$f" ]; then echo "ERROR: missing system output $$f"; missing=1; fi; \
	done; \
	for f in $(TASK_FILES); do \
		if [ ! -f "$(SYSTEM_ROOT)/$$f" ]; then \
			echo "ERROR: missing TASK_FILES entry $(SYSTEM_ROOT)/$$f"; missing=1; \
		fi; \
	done; if [ $$missing -ne 0 ]; then \
		echo "       build the system first: make -C ../system"; \
		exit 1; \
	fi
	@rm -rf "$(RAMFS_STAGING)"
	@mkdir -p "$(RAMFS_STAGING)/etc/kernel" "$(RAMFS_STAGING)/sbin" \
		"$(RAMFS_STAGING)/drivers/dgx.spark" "$(RAMFS_STAGING)/bin"
	@cp -p "$(SYSTEM_TREE)/etc/init.ramfs.bg.rd" "$(RAMFS_STAGING)/etc/init.ramfs.bg.rd"
	@cp -p "$(SYSTEM_ROOT)/etc/kernel/kernel.conf" "$(RAMFS_STAGING)/etc/kernel/"
	@cp -p "$(SYSTEM_ROOT)/etc/passwd" "$(SYSTEM_ROOT)/etc/group" \
		"$(RAMFS_STAGING)/etc/"
	@cp -p "$(INIT_RAMFS_SOURCE)" "$(RAMFS_STAGING)/etc/init.ramfs.rd"
	@cp -p "$(SYSTEM_ROOT)/sbin/init" "$(SYSTEM_ROOT)/sbin/core" \
		"$(SYSTEM_ROOT)/sbin/vfsd" "$(SYSTEM_ROOT)/sbin/sdfsd" \
		"$(SYSTEM_ROOT)/sbin/switchroot" "$(SYSTEM_ROOT)/sbin/sessiond" \
		"$(SYSTEM_ROOT)/sbin/sshd" "$(SYSTEM_ROOT)/sbin/sftp-server" \
		"$(RAMFS_STAGING)/sbin/"
	@cp -p "$(SYSTEM_ROOT)/etc/ssh_host_rsa_key.der" "$(RAMFS_STAGING)/etc/"
	@mkdir -p "$(RAMFS_STAGING)/lib/firmware/rtl_nic"
	@cp -p "../firmware/rtl_nic/rtl8127a-1.fw" "$(RAMFS_STAGING)/lib/firmware/rtl_nic/"
	@cp -p "../firmware/LICENSE.realtek" "$(RAMFS_STAGING)/lib/firmware/rtl_nic/"
	@cp -p "../firmware/LICENSE.mediatek" "$(RAMFS_STAGING)/lib/firmware/rtl_nic/"
	@mkdir -p "$(RAMFS_STAGING)/boot" "$(RAMFS_STAGING)/host"
	@cp -p "$(SYSTEM_ROOT)/bin/ipcserv" "$(SYSTEM_ROOT)/bin/shell" \
		"$(SYSTEM_ROOT)/bin/login" "$(SYSTEM_ROOT)/bin/session" \
		"$(SYSTEM_ROOT)/bin/bgrun" \
		"$(SYSTEM_ROOT)/bin/netprobe" "$(SYSTEM_ROOT)/bin/boot-watchdog" \
		"$(SYSTEM_ROOT)/bin/boot-logd" \
		"$(SYSTEM_ROOT)/bin/nvmeprobe" "$(SYSTEM_ROOT)/bin/pciprobe" \
		"$(SYSTEM_ROOT)/bin/gpuprobe" \
		"$(SYSTEM_ROOT)/bin/gspboot" \
		"$(SYSTEM_ROOT)/bin/gpuinit" \
		"$(SYSTEM_ROOT)/bin/llm" "$(SYSTEM_ROOT)/bin/llm_server" "$(SYSTEM_ROOT)/bin/kllm" "$(SYSTEM_ROOT)/bin/llmchk" "$(SYSTEM_ROOT)/bin/kllmchk" \
		"$(SYSTEM_ROOT)/bin/gputest" \
		"$(SYSTEM_ROOT)/bin/g2dcheck" \
		"$(SYSTEM_ROOT)/bin/g2dtest" \
		"$(SYSTEM_ROOT)/bin/gpudiag" \
		"$(SYSTEM_ROOT)/bin/pgltest" \
		"$(SYSTEM_ROOT)/bin/fsbench" \
		"$(SYSTEM_ROOT)/bin/memchk" \
		"$(SYSTEM_ROOT)/bin/nvbench" \
		"$(SYSTEM_ROOT)/bin/fatchk" \
		"$(SYSTEM_ROOT)/bin/ext4probe" \
		"$(SYSTEM_ROOT)/bin/hostchk" \
		"$(SYSTEM_ROOT)/bin/netchk" \
		"$(SYSTEM_ROOT)/bin/tempchk" \
		"$(SYSTEM_ROOT)/bin/nvmesmart" \
		"$(SYSTEM_ROOT)/bin/usbprobe" \
		"$(SYSTEM_ROOT)/bin/usbinit" \
		"$(SYSTEM_ROOT)/bin/btchk" \
		"$(SYSTEM_ROOT)/bin/randchk" \
		"$(SYSTEM_ROOT)/bin/zerchk" \
		"$(SYSTEM_ROOT)/bin/wdtchk" \
		"$(SYSTEM_ROOT)/bin/kmsgchk" \
		"$(SYSTEM_ROOT)/bin/clprobe" \
		"$(SYSTEM_ROOT)/bin/hdaprobe" \
		"$(SYSTEM_ROOT)/bin/hdachk" \
		"$(SYSTEM_ROOT)/bin/wavplayer" \
		"$(SYSTEM_ROOT)/bin/cltest" "$(SYSTEM_ROOT)/bin/clinfo" \
		"$(SYSTEM_ROOT)/bin/vector_add" \
		"$(SYSTEM_ROOT)/bin/saxpy" "$(SYSTEM_ROOT)/bin/matmul" \
		"$(SYSTEM_ROOT)/bin/freqchk" \
		"$(SYSTEM_ROOT)/bin/cpufreq" \
		"$(SYSTEM_ROOT)/bin/cpufreqd" \
		"$(SYSTEM_ROOT)/bin/powerchk" \
		"$(SYSTEM_ROOT)/bin/timechk" \
		"$(SYSTEM_ROOT)/bin/rtl8127probe" \
		"$(SYSTEM_ROOT)/bin/date" \
		"$(SYSTEM_ROOT)/bin/vkinfo" "$(SYSTEM_ROOT)/bin/vktest" \
		"$(SYSTEM_ROOT)/bin/fbshot" \
		"$(RAMFS_STAGING)/bin/"
	@cp -p "$(SYSTEM_ROOT)/bin/echo" "$(SYSTEM_ROOT)/bin/cat" \
		"$(SYSTEM_ROOT)/bin/uname" "$(SYSTEM_ROOT)/bin/ipconfig" \
		"$(SYSTEM_ROOT)/bin/ping" "$(SYSTEM_ROOT)/bin/wificonf" \
		"$(SYSTEM_ROOT)/bin/host" "$(RAMFS_STAGING)/bin/"
	@for t in $(ENGINE_DEBUG_TOOLS); do \
		cp -p "$(SYSTEM_ROOT)/bin/$$t" "$(RAMFS_STAGING)/bin/"; done
	@if [ -n "$(TASK_FILES)" ]; then \
		for f in $(TASK_FILES); do \
			dest="$(RAMFS_STAGING)/$$f"; \
			mkdir -p "$$(dirname "$$dest")"; \
			cp -p "$(SYSTEM_ROOT)/$$f" "$$dest"; \
		done; \
	fi
	@cp -p "$(SYSTEM_ROOT)/drivers/dgx.spark/uartd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/fbdisplayd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/g2dd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/hdad" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/usbhostd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/usbfat32fsd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/sdfat32fsd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/ext4fsd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/wland" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/tempd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/rtcd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/powerd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/rngd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/zerod" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/fulld" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/watchdogd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/kmsgd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/ethd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/btusbd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/btd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/hid_keybd" \
		"$(SYSTEM_ROOT)/drivers/dgx.spark/hid_moused" \
		"$(RAMFS_STAGING)/drivers/dgx.spark/"
	@mkdir -p "$(RAMFS_STAGING)/usr/lib/firmware/mediatek/mt7925"
	@cp -p "$(SYSTEM_ROOT)/usr/lib/firmware/mediatek/mt7925/"*.bin \
		"$(RAMFS_STAGING)/usr/lib/firmware/mediatek/mt7925/"
	@cp -p "$(SYSTEM_ROOT)/usr/lib/firmware/mediatek/mt7925/LICENSE.mediatek" \
		"$(RAMFS_STAGING)/usr/lib/firmware/mediatek/mt7925/"
	@mkdir -p "$(RAMFS_STAGING)/etc/wlan" "$(RAMFS_STAGING)/etc/x"
	@cp -p "$(SYSTEM_ROOT)/etc/wlan/network.json" "$(RAMFS_STAGING)/etc/wlan/"
	@cp -Rp "$(SYSTEM_ROOT)/etc/x/." "$(RAMFS_STAGING)/etc/x/"
	@mkdir -p "$(RAMFS_STAGING)/drivers" "$(RAMFS_STAGING)/apps/opengl/tuner" \
		"$(RAMFS_STAGING)/usr/system/fonts" "$(RAMFS_STAGING)/bin/x" \
		"$(RAMFS_STAGING)/sbin/x/xwm"
	@cp -p "$(SYSTEM_ROOT)/drivers/xserverd" "$(RAMFS_STAGING)/drivers/"
	@cp -p "$(SYSTEM_ROOT)/drivers/netd" "$(SYSTEM_ROOT)/drivers/fontd" \
		"$(RAMFS_STAGING)/drivers/"
	@cp -p "$(SYSTEM_ROOT)/bin/x/statusbar" "$(SYSTEM_ROOT)/bin/x/xlauncher" \
		"$(SYSTEM_ROOT)/bin/x/xsession" "$(RAMFS_STAGING)/bin/x/"
	@cp -p "$(SYSTEM_ROOT)/sbin/x/xim_none" "$(SYSTEM_ROOT)/sbin/x/xmouse" \
		"$(RAMFS_STAGING)/sbin/x/"
	@cp -p "$(SYSTEM_ROOT)/sbin/x/xwm/misa" "$(RAMFS_STAGING)/sbin/x/xwm/"
	@for d in xterm xfinder xapps setup utils/xcores sysmonitor; do \
		mkdir -p "$(RAMFS_STAGING)/apps/$$d"; \
		cp -Rp "$(SYSTEM_ROOT)/apps/$$d/." "$(RAMFS_STAGING)/apps/$$d/"; \
	done
	@cp -p "$(SYSTEM_ROOT)/apps/opengl/tuner/tuner" "$(RAMFS_STAGING)/apps/opengl/tuner/"
	@[ ! -f "$(SYSTEM_ROOT)/apps/opengl/tuner/tuner-bench" ] || cp -p "$(SYSTEM_ROOT)/apps/opengl/tuner/tuner-bench" "$(RAMFS_STAGING)/apps/opengl/tuner/"
	@mkdir -p "$(RAMFS_STAGING)/apps/opengl/cube"
	@cp -p "$(SYSTEM_ROOT)/apps/opengl/cube/cube" "$(RAMFS_STAGING)/apps/opengl/cube/"
	@cp -Rp "$(SYSTEM_ROOT)/apps/opengl/tuner/res" "$(RAMFS_STAGING)/apps/opengl/tuner/"
	@mkdir -p "$(RAMFS_STAGING)/apps/vulkan/vktuner" "$(RAMFS_STAGING)/apps/vulkan/vkteapot" "$(RAMFS_STAGING)/apps/vulkan/vkmatrix"
	@cp -p "$(SYSTEM_ROOT)/apps/vulkan/vktuner/vktuner" "$(RAMFS_STAGING)/apps/vulkan/vktuner/"
	@cp -Rp "$(SYSTEM_ROOT)/apps/vulkan/vktuner/res" "$(RAMFS_STAGING)/apps/vulkan/vktuner/"
	@cp -p "$(SYSTEM_ROOT)/apps/vulkan/vkteapot/vkteapot" "$(RAMFS_STAGING)/apps/vulkan/vkteapot/"
	@[ ! -d "$(SYSTEM_ROOT)/apps/vulkan/vkteapot/res" ] || cp -Rp "$(SYSTEM_ROOT)/apps/vulkan/vkteapot/res" "$(RAMFS_STAGING)/apps/vulkan/vkteapot/"
	@cp -p "$(SYSTEM_ROOT)/apps/vulkan/vkmatrix/vkmatrix" "$(RAMFS_STAGING)/apps/vulkan/vkmatrix/"
	@[ ! -d "$(SYSTEM_ROOT)/apps/vulkan/vkmatrix/res" ] || cp -Rp "$(SYSTEM_ROOT)/apps/vulkan/vkmatrix/res" "$(RAMFS_STAGING)/apps/vulkan/vkmatrix/"
	@cp -p "$(EWOKOS_ROOT)/projects/usr/system/fonts/Hack-Regular.ttf" \
		"$(RAMFS_STAGING)/usr/system/fonts/system.ttf"
	@mkdir -p "$(RAMFS_STAGING)/usr/x/themes" "$(RAMFS_STAGING)/usr/x/xwm" \
		"$(RAMFS_STAGING)/usr/x/xlauncher" "$(RAMFS_STAGING)/usr/system/icons" \
		"$(RAMFS_STAGING)/usr/system/images" "$(RAMFS_STAGING)/home/misa" \
		"$(RAMFS_STAGING)/home/root"
	@cp -Rp "$(SYSTEM_ROOT)/usr/x/themes/misa" "$(RAMFS_STAGING)/usr/x/themes/"
	@cp -Rp "$(SYSTEM_ROOT)/usr/x/xwm/misa" "$(RAMFS_STAGING)/usr/x/xwm/"
	@cp -Rp "$(SYSTEM_ROOT)/usr/x/xlauncher/." "$(RAMFS_STAGING)/usr/x/xlauncher/"
	@cp -Rp "$(SYSTEM_ROOT)/usr/system/icons/." "$(RAMFS_STAGING)/usr/system/icons/"
	@cp -Rp "$(SYSTEM_ROOT)/usr/system/images/." "$(RAMFS_STAGING)/usr/system/images/"
	@cp -p "$(SYSTEM_ROOT)/usr/system/fonts.json" "$(RAMFS_STAGING)/usr/system/"
	@cp -p "$(SYSTEM_ROOT)/usr/system/fonts/Menlo.ttf" \
		"$(SYSTEM_ROOT)/usr/system/fonts/decterm.ttf" \
		"$(SYSTEM_ROOT)/usr/system/fonts/Hack-Regular.ttf" \
		"$(SYSTEM_ROOT)/usr/system/fonts/Courier-Prime.ttf" \
		"$(RAMFS_STAGING)/usr/system/fonts/"
	@: > "$(RAMFS_STAGING)/home/misa/.keep"
	@: > "$(RAMFS_STAGING)/home/root/.keep"
	@mkdir -p "$(RAMFS_STAGING)/models"
	@cp -p "$(SYSTEM_ROOT)/models/ops.cubin" "$(SYSTEM_ROOT)/models/kllm_ops.cubin" "$(RAMFS_STAGING)/models/"
	@mkdir -p "$(RAMFS_STAGING)/firmware"
	@cp -p "$(GSP_FW)" "$(RAMFS_STAGING)/firmware/gsp_ga10x.bin"
	@cp -p "$(SYSTEM_ROOT)/drivers/displaymand" \
		"$(RAMFS_STAGING)/drivers/"
	@cp -p "$(SYSTEM_ROOT)/drivers/timerd" "$(SYSTEM_ROOT)/drivers/timed" \
		"$(SYSTEM_ROOT)/drivers/piped" "$(SYSTEM_ROOT)/drivers/ramfsd" \
		"$(SYSTEM_ROOT)/drivers/nulld" "$(SYSTEM_ROOT)/drivers/logd" \
		"$(RAMFS_STAGING)/drivers/"
	@dd if=/dev/zero of="$@" bs=1k count=$$(expr $(INITRAMFS_MB) \* 1024)
	@mke2fs -t ext3 -b 4096 -I 128 -J size=4 "$@"
	@cd "$(RAMFS_STAGING)" && find . -type f | e2cp -ap -G0 -O0 -d "$(abspath $@):$(empty)/"
	@echo "==== $@ created from kernel/system outputs ===="

# ESP-ready bundle for direct installation onto an EFI partition
# (tools/install-esp.sh copies dist/EFI/ewokos to <esp>/EFI/ewokos).
dist: all
	rm -rf dist
	mkdir -p dist/EFI/ewokos
	cp -p $(LOADER_EFI) dist/EFI/ewokos/BOOTAA64.EFI
	cp -p $(KERNEL_IMAGE) dist/EFI/ewokos/KERNEL.BIN
	cp -p $(INITRAMFS_IMAGE) dist/EFI/ewokos/ROOTFS.IMG
	@echo "==== dist/EFI/ewokos ready (BOOTAA64.EFI KERNEL.BIN ROOTFS.IMG) ===="

$(LOADER_EFI): $(LOADER_ELF) mkpefi.py
	python3 mkpefi.py $(LOADER_ELF) $(LOADER_EFI) 10

$(LOADER_ELF): $(LOADER_OBJ) linker.ld
	$(LD) $(LOADER_OBJ) $(LOADER_LDFLAGS) -o $@

$(LOADER_OBJ): main.c efi.h FORCE
	$(CC) $(LOADER_CFLAGS) -c $< -o $@

clean:
	rm -f $(LOADER_OBJ) $(LOADER_ELF) $(LOADER_EFI) \
		$(KERNEL_IMAGE) $(INITRAMFS_IMAGE)
	rm -rf build/initramfs

FORCE:
