# gaokun3 (MateBook E Go) SC8280XP Iris VPU daemon; see README.md.
include ../../../../system/make.inc
SYS_DIR=$(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = ../../build

LDFLAGS = -L $(BUILD_DIR)/lib
CFLAGS += -I $(BUILD_DIR)/include -I ../../../../include

SRCS = vpud.c vpu_core.c vpu_clock.c vpu_rails.c vpu_smmu.c vpu_fw.c \
       vpu_fw_scm.c vpu_hfi.c vpu_h264.c vpu_decode.c vpu_hw.c vpu_os.c
OBJS = $(addprefix $(ARCH)/,$(SRCS:.c=.o))
TARGET = $(TARGET_DIR)/drivers/matebook/vpud

$(TARGET): $(OBJS) $(BUILD_DIR)/lib/libewoksys.a
	@mkdir -p $(dir $@)
	$(LD) -Ttext=100 $(OBJS) -o $(TARGET) $(LDFLAGS) $(EWOK_LIBC)

$(ARCH)/%.o: %.c
	@mkdir -p $(ARCH)
	$(CC) $(CFLAGS) -c $< -o $@

test:
	sh tests/run.sh

clean:
	rm -f $(OBJS) $(ARCH)/*.d $(TARGET)

.PHONY: all test clean
