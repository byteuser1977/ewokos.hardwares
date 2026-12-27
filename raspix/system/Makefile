include make.inc

# default to parallel build; sub-makes share the jobserver via $(MAKE)
ifeq ($(MAKELEVEL),0)
ifeq ($(filter -j%,$(MAKEFLAGS)),)
NPROCS := $(shell sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)
MAKEFLAGS += -j$(NPROCS)
endif
endif

EWOKOS_ROOT_DIR = $(ewokos)
SYS_ROOT_DIR = ${EWOKOS_ROOT_DIR}/system
INST_DIR = /usr/local/ewokos
BUILD_DIR = $(SYS_ROOT_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = $(BUILD_DIR)/rootfs

HW_KERNEL_DIR = ../kernel

all: x
	@echo "all done."

include $(SYS_ROOT_DIR)/platform/make.inc

basic: basic_sys
	@$(MAKE) final

network: network_sys
	@$(MAKE) final

gui: gui_sys
	@$(MAKE) final

x: x_sys
	@$(MAKE) final

basic_sys: kernel_heads ewok_heads
	rm -f $(BUILD_DIR)/lib/libbsp.a
	mkdir -p $(TARGET_DIR)/drivers/$(HW)
	$(MAKE) -C libs
	$(MAKE) -C $(SYS_ROOT_DIR)/basic
	$(MAKE) -C bin
	$(MAKE) -C drivers basic
	@mkdir -p ${TARGET_DIR}/etc
	@cp -Rp etc/basic/. ${TARGET_DIR}/etc/

network_sys: basic_sys
	$(MAKE) -C $(SYS_ROOT_DIR)/network
	$(MAKE) -C drivers network
	@mkdir -p ${TARGET_DIR}/etc
	@cp -Rp etc/network/. ${TARGET_DIR}/etc/

gui_sys: basic_sys
	$(MAKE) -C $(SYS_ROOT_DIR)/gui
	$(MAKE) -C drivers gui
	@mkdir -p ${TARGET_DIR}/etc
	@cp -Rp etc/gui/. ${TARGET_DIR}/etc/

x_sys: gui_sys network_sys
	$(MAKE) -C $(SYS_ROOT_DIR)/xwin
	@mkdir -p ${TARGET_DIR}/etc
	@cp -Rp etc/xwin/. ${TARGET_DIR}/etc/


kernel:
	$(MAKE) -C $(HW_KERNEL_DIR)

kclean:
	$(MAKE) -C $(HW_KERNEL_DIR) clean

run: kernel
	$(MAKE) -C $(HW_KERNEL_DIR) run

CLEAN_DIRS = bin libs drivers $(SYS_ROOT_DIR)/xwin $(SYS_ROOT_DIR)/gui $(SYS_ROOT_DIR)/network $(SYS_ROOT_DIR)/basic
clean:
ifneq ($(CLEAN_PROJS_ONLY),)
	@$(MAKE) projs_clean PROJ_CLEAN_DIRS="$(PROJ_GOALS)"
else
	@for dir in $(CLEAN_DIRS); do \
		$(MAKE) -C $$dir clean; \
	done
	$(MAKE) -C $(EWOKOS_ROOT_DIR)/projects HW=$(HW) clean
	rm -fr $(BUILD_DIR)
	rm -fr $(FINAL_DIR)
endif


ifeq ($(FS),)
FS=ext3
endif

SD = root_$(ARCH).img
EXT3_FEATURES = has_journal,ext_attr,resize_inode,dir_index,filetype,sparse_super,large_file
BOOTFS_DIR ?= $(EWOKOS_ROOT_DIR)/tools/bootfs/raspix
SDCARD_IMG ?= ewokos_sdcard.img
SDCARD_SCRIPT = $(EWOKOS_ROOT_DIR)/tools/make_sdcard_img.py

.PHONY: sd sdcard verify-sdcard
sd:
	@echo "\n====building ${FS} format sdcard rootfs image===="
#512M ext2/ext3 sd
	dd if=/dev/zero of=${SD} bs=1k count=512k status=none
#make ext2/ext3 fs with: block_size=4096 inode_size=128; pin features accepted
#by kernel ext3_validate_super() so host mke2fs.conf defaults cannot break boot.
	mke2fs -q -F -t ${FS} -b 4096 -I 128 -L rootfs -O $(EXT3_FEATURES) ${SD}

	cd $(FINAL_DIR); \
	find . -type f | e2cp -ap -G0 -O0 -d ../${SD}:/

	@echo "==== ${FS} format rootfs image created  ====\n"

# Full MBR SD card image (FAT32 bootfs + ext3 rootfs) with post-build checks.
# Only depends on kernel + sd and packs the existing $(FINAL_DIR); it never
# re-runs `make x`, so outputs installed by `make projs` stay intact.
# Usage after `make x` and `make projs ...`: `make sdcard`.
sdcard: kernel sd
	python3 $(SDCARD_SCRIPT) --boot-dir $(BOOTFS_DIR) \
		--kernel $(HW_KERNEL_DIR)/kernel8.img \
		--rootfs $(SD) --out $(SDCARD_IMG)

verify-sdcard:
	python3 $(SDCARD_SCRIPT) --verify-image $(SDCARD_IMG)
