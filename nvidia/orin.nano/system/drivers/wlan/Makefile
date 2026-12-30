include ../../make.inc
SYS_DIR=$(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = $(BUILD_DIR)/rootfs

LDFLAGS = -L $(BUILD_DIR)/lib
CFLAGS += -I $(BUILD_DIR)/include

WIFIPROBE_OBJS = $(ARCH)/wifiprobe.o
WIFIPROBE = $(TARGET_DIR)/drivers/$(HW)/wifiprobe

WLAND_OBJS = $(ARCH)/wland.o $(ARCH)/wpa.o $(ARCH)/aes.o $(ARCH)/pbkdf2.o $(ARCH)/qbuf.o
WLAND = $(TARGET_DIR)/drivers/$(HW)/wland

all: $(WIFIPROBE) $(WLAND)

$(WIFIPROBE): $(WIFIPROBE_OBJS) \
		$(SDK_DIR)/lib/libewoksys.a $(SDK_DIR)/lib/libbsp.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(WIFIPROBE_OBJS) -o $(WIFIPROBE) $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

$(WLAND): $(WLAND_OBJS) \
		$(SDK_DIR)/lib/libewoksys.a $(SDK_DIR)/lib/libbsp.a \
		$(SDK_DIR)/lib/libtinyjson.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(WLAND_OBJS) -o $(WLAND) $(LDFLAGS) -ltinyjson $(BSP_LFLAGS) $(EWOK_LIBC)

$(ARCH)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(WIFIPROBE_OBJS) $(WLAND_OBJS) $(WIFIPROBE) $(WLAND)

.PHONY: all clean
