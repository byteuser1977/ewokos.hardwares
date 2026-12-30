include ../../make.inc
SYS_DIR=$(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = $(BUILD_DIR)/rootfs

LDFLAGS = -L $(BUILD_DIR)/lib

CFLAGS += -I. -Icompat -Imt7925 -I $(BUILD_DIR)/include \
	  -I ../../libs/bsp/include -I ../../../include

WLAN_OBJS = \
	$(ARCH)/mt7925/core.o \
	$(ARCH)/mt7925/reg.o \
	$(ARCH)/mt7925/dma.o \
	$(ARCH)/mt7925/mcu.o \
	$(ARCH)/mt7925/fw.o \
	$(ARCH)/mt7925/mlme.o \
	$(ARCH)/mt7925/data.o \
	$(ARCH)/utils/config.o \
	$(ARCH)/utils/log.o \
	$(ARCH)/utils/utils.o \
	$(ARCH)/utils/pbkdf2.o \
	$(ARCH)/utils/aes.o \
	$(ARCH)/utils/skb.o \
	$(ARCH)/utils/qbuf.o \
	$(ARCH)/main.o

WLAN = $(TARGET_DIR)/drivers/$(HW)/wland

$(WLAN): $(WLAN_OBJS) \
		$(SDK_DIR)/lib/libewoksys.a \
		$(SDK_DIR)/lib/libbsp.a \
		$(SDK_DIR)/lib/libtinyjson.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(WLAN_OBJS) -o $(WLAN) $(LDFLAGS) -ltinyjson $(BSP_LFLAGS) $(EWOK_LIBC)
	mkdir -p $(TARGET_DIR)/etc/wlan/
	cp -r network.json $(TARGET_DIR)/etc/wlan/

$(ARCH)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(WLAN_OBJS) $(WLAN)
