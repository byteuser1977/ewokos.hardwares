include ../../make.inc
SYS_DIR=$(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = $(BUILD_DIR)/rootfs

LDFLAGS = -L $(BUILD_DIR)/lib
CFLAGS += -I $(BUILD_DIR)/include -I ../displayd -I ../../bin -I ../../bin/hevc -std=gnu11

TASK_OBJS = $(ARCH)/m4avdd.o $(ARCH)/avd_h264.o $(ARCH)/hevc_h265.o $(ARCH)/hevc_h2645.o
TASK = $(TARGET_DIR)/drivers/$(HW)/avdd

$(TASK): $(TASK_OBJS) $(BUILD_DIR)/lib/libewoksys.a $(BUILD_DIR)/lib/libbsp.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(TASK_OBJS) -o $(TASK) $(LDFLAGS) $(BSP_LFLAGS) $(EWOK_LIBC)

$(ARCH)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(ARCH)/avd_h264.o: ../../bin/avd_h264.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(ARCH)/hevc_h265.o: ../../bin/hevc/h265.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I ../../bin/hevc -c $< -o $@

$(ARCH)/hevc_h2645.o: ../../bin/hevc/h2645.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I ../../bin/hevc -c $< -o $@

clean:
	rm -f $(TASK_OBJS) $(TASK)
.PHONY: clean
