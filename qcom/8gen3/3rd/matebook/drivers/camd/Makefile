# gaokun3 (MateBook E Go) HI846 camera daemon; see README.md.
include ../../../../system/make.inc
SYS_DIR=$(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = ../../build

LDFLAGS = -L $(BUILD_DIR)/lib
CFLAGS += -I $(BUILD_DIR)/include -I ../../../../include

SRCS = camd.c camera_service.c raw10.c cam_hw.c cam_i2c.c cam_rails.c \
       camcc.c camss.c hi846.c cam_smmu.c gaokun_i2c.c
OBJS = $(addprefix $(ARCH)/,$(SRCS:.c=.o))
TARGET = $(TARGET_DIR)/drivers/matebook/camd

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
