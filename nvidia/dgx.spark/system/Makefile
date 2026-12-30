include make.inc

# default to parallel build; sub-makes share the jobserver via $(MAKE)
ifeq ($(MAKELEVEL),0)
ifeq ($(filter -j%,$(MAKEFLAGS)),)
NPROCS := $(shell sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)
MAKEFLAGS += -j$(NPROCS)
endif
endif

EWOKOS_ROOT_DIR = $(ewokos)
SYS_ROOT_DIR = $(EWOKOS_ROOT_DIR)/system
BUILD_DIR = $(SYS_ROOT_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = $(BUILD_DIR)/rootfs

# External OpenRM 580 source tree for the GB10 GSP-RM/CE/PGL daemon.  Kept
# outside the repo; override with NVSRC=... and WITH_GPU=0 to skip it.
NVSRC ?=
WITH_GPU ?= 1

# The board's wlan driver reads /etc/wlan/network.json at boot.  The in-tree
# template is empty; pass WLAN_CFG=.<json> with real credentials for a local
# build instead of committing secrets.
WLAN_CFG ?= $(CURDIR)/drivers/wlan/network.json

include $(SYS_ROOT_DIR)/platform/make.inc

# platform/make.inc clears .DEFAULT_GOAL; pin it so a plain `make` builds all.
.DEFAULT_GOAL := all

all: apps_sys gpu_sys
	@$(MAKE) final
	@echo "all done."

# Layer targets mirror the shared system tree order: basic -> network -> gui
# -> x -> apps, each staging the boot RAMFS rootfs and copying it into the
# board-local FINAL_DIR (build_$(ARCH)) that efi/ packages.
basic: basic_sys
	@$(MAKE) final

network: network_sys
	@$(MAKE) final

gui: gui_sys
	@$(MAKE) final

x: x_sys
	@$(MAKE) final

apps: apps_sys
	@$(MAKE) final

gpu: gpu_sys
	@$(MAKE) final

platform_headers:
	@mkdir -p $(BUILD_DIR)/include
	@cp -p ../include/qcom8gen3_platform.h $(BUILD_DIR)/include/
	@cp -p ../include/dgx_spark.h ../include/gpu_dev.h $(BUILD_DIR)/include/

HOST_KEY = $(BUILD_DIR)/etc/ssh_host_rsa_key.der
ssh_host_key: $(HOST_KEY)

$(HOST_KEY):
	@mkdir -p $(dir $@)
	openssl genrsa -out $(BUILD_DIR)/ssh_host_rsa_key.pem 2048 2>/dev/null
	openssl rsa -in $(BUILD_DIR)/ssh_host_rsa_key.pem -outform DER -out $@ 2>/dev/null
	chmod 600 $@

firmware:
	@mkdir -p $(TARGET_DIR)/usr/lib/firmware/mediatek/mt7925 \
		$(TARGET_DIR)/lib/firmware/rtl_nic
	@cp -p firmware/mediatek/mt7925/*.bin \
		$(TARGET_DIR)/usr/lib/firmware/mediatek/mt7925/
	@cp -p firmware/LICENSE.mediatek firmware/README.md \
		$(TARGET_DIR)/usr/lib/firmware/mediatek/mt7925/
	@cp -p ../firmware/mediatek/mt7925/*.bin \
		$(TARGET_DIR)/usr/lib/firmware/mediatek/mt7925/
	@cp -p ../firmware/rtl_nic/rtl8127a-1.fw \
		$(TARGET_DIR)/lib/firmware/rtl_nic/
	@cp -p ../firmware/LICENSE.realtek ../firmware/LICENSE.mediatek \
		$(TARGET_DIR)/lib/firmware/rtl_nic/

basic_sys: kernel_heads ewok_heads platform_headers ssh_host_key firmware
	rm -f $(BUILD_DIR)/lib/libbsp.a
	mkdir -p $(TARGET_DIR)/drivers/$(HW)
	$(MAKE) -C libs
	$(MAKE) -C $(SYS_ROOT_DIR)/basic
	$(MAKE) -C drivers basic
	$(MAKE) -C tools
	@mkdir -p ${TARGET_DIR}/etc
	@cp -p $(HOST_KEY) ${TARGET_DIR}/etc/ssh_host_rsa_key.der
	@cp -Rp etc/basic/. ${TARGET_DIR}/etc/
	@mkdir -p ${TARGET_DIR}/etc/x
	@cp -Rp etc/x/. ${TARGET_DIR}/etc/x/

network_sys: basic_sys
	$(MAKE) -C $(SYS_ROOT_DIR)/network
	@mkdir -p ${TARGET_DIR}/etc/wlan
	@cp -p $(WLAN_CFG) ${TARGET_DIR}/etc/wlan/network.json

gui_sys: network_sys
	$(MAKE) -C $(SYS_ROOT_DIR)/gui mkdirs
	$(MAKE) -C $(SYS_ROOT_DIR)/gui/libs
	$(MAKE) -C $(SYS_ROOT_DIR)/gui/bin
	$(MAKE) -C $(SYS_ROOT_DIR)/gui/drivers/displaymand
	$(MAKE) -C $(SYS_ROOT_DIR)/gui/drivers/g2dd
	$(MAKE) -C $(SYS_ROOT_DIR)/gui/drivers/usbhostd
	$(MAKE) -C $(SYS_ROOT_DIR)/gui/drivers/usbfat32fsd
	$(MAKE) -C $(SYS_ROOT_DIR)/gui/drivers/fontd
	$(MAKE) -C $(SYS_ROOT_DIR)/gui/drivers/hid_keybd
	$(MAKE) -C $(SYS_ROOT_DIR)/gui/drivers/hid_moused
	@mkdir -p ${TARGET_DIR}/etc
	@cp -Rp $(SYS_ROOT_DIR)/gui/etc/. ${TARGET_DIR}/etc/

x_sys: gui_sys
	# xserverd/xwm(misa)/statusbar/xlauncher/xsession + session apps.
	$(MAKE) -C $(SYS_ROOT_DIR)/xwin
	# Board x.json/xinit.rd stay authoritative over the shared xwin defaults.
	@mkdir -p ${TARGET_DIR}/etc/x
	@cp -Rp etc/x/. ${TARGET_DIR}/etc/x/

# Projects compiled against the staged SDK: shared graphics runtimes plus the
# board RAMFS's test/demo applications.
apps_sys: x_sys
	$(MAKE) -C $(EWOKOS_ROOT_DIR)/projects HW=$(HW) ARCH=$(ARCH) opengl vulkan imgui
	$(MAKE) -C $(EWOKOS_ROOT_DIR)/projects HW=$(HW) ARCH=$(ARCH) opencl
	$(MAKE) -C $(EWOKOS_ROOT_DIR)/projects/3dapps/opengl/tuner HW=$(HW) ARCH=$(ARCH)
	$(MAKE) -C $(EWOKOS_ROOT_DIR)/projects/3dapps/opengl/cube HW=$(HW) ARCH=$(ARCH)
	$(MAKE) -C $(EWOKOS_ROOT_DIR)/projects/3dapps/vulkan/vktuner HW=$(HW) ARCH=$(ARCH)
	$(MAKE) -C $(EWOKOS_ROOT_DIR)/projects/3dapps/vulkan/vkteapot HW=$(HW) ARCH=$(ARCH)
	$(MAKE) -C $(EWOKOS_ROOT_DIR)/projects/3dapps/vulkan/vkmatrix HW=$(HW) ARCH=$(ARCH)
	$(MAKE) -C $(EWOKOS_ROOT_DIR)/projects/vulkan/bin HW=$(HW) ARCH=$(ARCH)
	$(MAKE) -C $(EWOKOS_ROOT_DIR)/projects/opencl/bin HW=$(HW) ARCH=$(ARCH)
	$(MAKE) -C $(EWOKOS_ROOT_DIR)/projects/llm HW=$(HW) ARCH=$(ARCH)
	$(MAKE) -C $(EWOKOS_ROOT_DIR)/projects/kllm HW=$(HW) ARCH=$(ARCH)
	@mkdir -p $(TARGET_DIR)/models
	@cp -p $(EWOKOS_ROOT_DIR)/projects/kuda/cubin/ops.dgx.cubin $(TARGET_DIR)/models/ops.cubin

gpu_sys: basic_sys
	@if [ "$(WITH_GPU)" = "0" ]; then \
		:; \
	elif [ -n "$(NVSRC)" ]; then \
		$(MAKE) -C ../gpu NVSRC="$(NVSRC)" \
			EWOKOS_ROOT="$(EWOKOS_ROOT_DIR)" SDK_DIR="$(BUILD_DIR)"; \
	elif [ ! -x ../gpu/build/gpuinit ]; then \
		echo "ERROR: gpuinit needs the OpenRM 580 source tree: pass NVSRC=... (or WITH_GPU=0)" >&2; \
		exit 1; \
	fi
	@if [ -x ../gpu/build/gpuinit ]; then \
		mkdir -p $(TARGET_DIR)/bin; \
		cp -p ../gpu/build/gpuinit $(TARGET_DIR)/bin/; \
	fi

CLEAN_DIRS = libs drivers tools $(SYS_ROOT_DIR)/basic $(SYS_ROOT_DIR)/network \
	$(SYS_ROOT_DIR)/gui $(SYS_ROOT_DIR)/xwin
clean:
	@for dir in $(CLEAN_DIRS); do \
		$(MAKE) -C $$dir clean; \
	done
	$(MAKE) -C $(EWOKOS_ROOT_DIR)/projects HW=$(HW) ARCH=$(ARCH) clean
	$(MAKE) -C ../gpu clean
	rm -fr $(BUILD_DIR)
	rm -fr $(FINAL_DIR)

.PHONY: all basic basic_sys network network_sys gui gui_sys x x_sys apps \
	apps_sys gpu gpu_sys platform_headers ssh_host_key firmware clean
