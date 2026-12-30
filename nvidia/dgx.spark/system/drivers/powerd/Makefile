include ../../make.inc
SYS_DIR=$(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = $(BUILD_DIR)/rootfs

LDFLAGS = -L $(BUILD_DIR)/lib
CFLAGS += -I $(BUILD_DIR)/include -I ../../include -I ../../libs/bsp/include

POWERD_OBJS = $(ARCH)/powerd.o
POWERD = $(TARGET_DIR)/drivers/$(HW)/powerd

$(POWERD): $(POWERD_OBJS) $(SDK_DIR)/lib/libewoksys.a 
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(POWERD_OBJS) -o $@ $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

$(ARCH)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(POWERD_OBJS) $(POWERD)
