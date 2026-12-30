include ../../make.inc
SYS_DIR=$(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = $(BUILD_DIR)/rootfs
TARGET = $(TARGET_DIR)/drivers/$(HW)/wland

BASE_CFLAGS = $(CFLAGS) -I. -I $(BUILD_DIR)/include -I $(SYS_DIR)/network/libs/socket/include
LDFLAGS = -L $(BUILD_DIR)/lib

WLAN_OBJS = \
	$(ARCH)/main.o \
	$(ARCH)/m4_wifi.o \
	$(ARCH)/m4_wlan_fw.o \
	$(ARCH)/brcm/command.o \
	$(ARCH)/utils/config.o \
	$(ARCH)/utils/log.o \
	$(ARCH)/utils/utils.o \
	$(ARCH)/utils/pbkdf2.o \
	$(ARCH)/utils/skb.o \
	$(ARCH)/plat_smc.o \
	$(ARCH)/plat_asc.o \
	$(ARCH)/plat_rtkit.o \
	$(ARCH)/plat_m4_plat.o \
	$(ARCH)/plat_m4_dart.o \
	$(ARCH)/plat_adt_stub.o \
	$(ARCH)/plat_kboot_stub.o \
	$(ARCH)/plat_iova.o

$(TARGET): $(WLAN_OBJS) $(BUILD_DIR)/lib/libewoksys.a \
		$(BUILD_DIR)/lib/libbsp.a $(BUILD_DIR)/lib/libtinyjson.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(WLAN_OBJS) -o $@ $(LDFLAGS) -ltinyjson $(BSP_LFLAGS) $(EWOK_LIBC)
	@mkdir -p $(TARGET_DIR)/etc/wlan
	@if [ ! -f $(TARGET_DIR)/etc/wlan/network.json ]; then \
		cp network.json $(TARGET_DIR)/etc/wlan/; \
	fi
	@chmod 0777 $(TARGET_DIR)/etc/wlan
	@chmod 0666 $(TARGET_DIR)/etc/wlan/network.json

$(ARCH)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(BASE_CFLAGS) -c $< -o $@

$(ARCH)/brcm/%.o: brcm/%.c
	@mkdir -p $(dir $@)
	$(CC) $(BASE_CFLAGS) -c $< -o $@

$(ARCH)/utils/%.o: utils/%.c
	@mkdir -p $(dir $@)
	$(CC) $(BASE_CFLAGS) -c $< -o $@

PLAT_CFLAGS = $(CFLAGS) -I $(BUILD_DIR)/include -I../displayd -I../../../kernel/bsp -std=gnu11

$(ARCH)/plat_%.o: ../displayd/%.c
	@mkdir -p $(dir $@)
	$(CC) $(PLAT_CFLAGS) -c $< -o $@

clean:
	rm -f $(WLAN_OBJS) $(TARGET)

.PHONY: clean
