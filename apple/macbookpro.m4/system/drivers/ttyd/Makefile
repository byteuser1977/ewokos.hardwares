include ../../make.inc
SYS_DIR=$(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = $(BUILD_DIR)/rootfs
LDFLAGS = -L $(BUILD_DIR)/lib
CFLAGS += -I $(BUILD_DIR)/include

TTYD_OBJS = $(ARCH)/ttyd.o
TTYD = $(TARGET_DIR)/drivers/$(HW)/ttyd

$(TTYD): $(TTYD_OBJS) $(BUILD_DIR)/lib/libewoksys.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(TTYD_OBJS) -o $@ $(LDFLAGS) $(EWOK_LIBC)

$(ARCH)/ttyd.o: ttyd.c
	@mkdir -p $(ARCH)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(TTYD_OBJS) $(TTYD)

.PHONY: clean
