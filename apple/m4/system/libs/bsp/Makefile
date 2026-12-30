include ../../make.inc
SYS_DIR=$(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = $(BUILD_DIR)

LDFLAGS = -L $(TARGET_DIR)/lib

CFLAGS += -I $(SYS_DIR)/basic/libc/libewoksys/ewoksys/include \
	-I $(SYS_DIR)/basic/libs/sd/include \
	-I $(SYS_DIR)/basic/libs/gpio/include \
	-I $(SYS_DIR)/gui/libs/usb/include \
	-I $(SYS_DIR)/gui/libs/hid/include \
	-I $(MAKEINC_DIR)/../include \
	-I ../../drivers/displayd \
	-I $(SYS_DIR)/gui/libs/g2dclient/include \
	-I $(SYS_DIR)/gui/libs/bt/include \
	-I ../agx/include \
	-I include -I $(TARGET_DIR)/include -std=gnu11

LIB_BSP_OBJS = $(ARCH)/src/bsp_init.o \
	$(ARCH)/src/bsp_bootfs.o \
	$(ARCH)/src/bsp_sd.o \
	$(ARCH)/src/bsp_nvme.o \
	$(ARCH)/src/bsp_gpio.o \
	$(ARCH)/src/bsp_dart_pt.o \
	$(ARCH)/src/bsp_dart_hw.o \
	$(ARCH)/src/bsp_m4_dart_shared.o \
	$(ARCH)/src/bsp_pci.o \
	$(ARCH)/src/bsp_eth.o \
	$(ARCH)/src/bsp_eth_virtio.o \
	$(ARCH)/src/xhci.o \
	$(ARCH)/src/dwc3.o \
	$(ARCH)/src/bsp_usb.o \
	$(ARCH)/src/bsp_usbbt_stub.o \
	$(ARCH)/src/bsp_bt.o \
	$(ARCH)/src/bsp_sart.o \
	$(ARCH)/src/bsp_m4_rtkit_support.o \
	$(ARCH)/src/m4_plat.o \
	$(ARCH)/src/m4_dart.o \
	$(ARCH)/src/adt_stub.o \
	$(ARCH)/src/kboot_stub.o \
	$(ARCH)/src/iova.o \
	$(ARCH)/src/asc.o \
	$(ARCH)/src/rtkit.o \
	$(ARCH)/src/bsp_g2d.o \
	$(ARCH)/src/bsp_g3d.o \
	$(ARCH)/src/bsp_m4_kllm.o \
	$(ARCH)/src/bsp_ane.o \
	$(ARCH)/src/bsp_cl.o \
	$(ARCH)/src/bsp_i2c.o \
	$(ARCH)/src/bsp_cs42l84.o \
	$(ARCH)/src/bsp_tas2764.o \
	$(ARCH)/src/bsp_spmi.o \
	$(ARCH)/src/bsp_usbpd.o \
	$(ARCH)/src/bsp_aop.o \
	$(ARCH)/src/bsp_admac.o \
	$(ARCH)/src/bsp_usbc.o \
	$(ARCH)/src/bsp_acio.o \
	$(ARCH)/src/afk.o \
	$(ARCH)/src/parser.o

BSP = $(TARGET_DIR)/lib/libbsp.a

$(BSP): $(LIB_BSP_OBJS) $(BUILD_DIR)/lib/libagx.a
	@mkdir -p $(TARGET_DIR)/lib
	$(AR) rcs $(BSP) $(LIB_BSP_OBJS) $(BUILD_DIR)/lib/libagx.a
	mkdir -p $(TARGET_DIR)/include
	cp -r include/* $(TARGET_DIR)/include

$(ARCH)/src/m4_plat.o $(ARCH)/src/m4_dart.o $(ARCH)/src/adt_stub.o \
$(ARCH)/src/kboot_stub.o $(ARCH)/src/iova.o $(ARCH)/src/asc.o $(ARCH)/src/rtkit.o \
$(ARCH)/src/afk.o: $(ARCH)/src/%.o: ../../drivers/displayd/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(ARCH)/src/parser.o: $(ARCH)/src/%.o: ../../drivers/displayd/dcp/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(LIB_BSP_OBJS)
	rm -f $(BSP)

.PHONY: clean
