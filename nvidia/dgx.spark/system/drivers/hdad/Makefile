include ../../make.inc
SYS_DIR=$(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = $(BUILD_DIR)/rootfs

LDFLAGS = -L $(BUILD_DIR)/lib
CFLAGS += -I $(BUILD_DIR)/include -I ../../include -I ../../libs/bsp/include

HDAD_OBJS = $(ARCH)/hdad.o
HDAD = $(TARGET_DIR)/drivers/$(HW)/hdad

$(HDAD): $(HDAD_OBJS) $(SDK_DIR)/lib/libewoksys.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(HDAD_OBJS) -o $@ $(LDFLAGS) $(EWOK_LIBC)

$(ARCH)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(HDAD_OBJS)
