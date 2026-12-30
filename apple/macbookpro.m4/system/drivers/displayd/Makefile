include ../../make.inc
SYS_DIR=$(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = $(BUILD_DIR)/rootfs

LDFLAGS = -L $(BUILD_DIR)/lib
CFLAGS += -I $(BUILD_DIR)/include -I. -I../../../kernel/bsp -std=gnu11

SRCS = displayd.c m4_plat.c m4_dart.c adt_stub.c kboot_stub.c pmgr_stub.c \
	sart_stub.c asc.c rtkit.c smc.c afk.c dcp.c dcp_iboot.c iova.c \
	dcp/parser.c dcp/dpav_ep.c dcp/dcp_audio.c dcp/dptx_port_ep.c \
	dcp/dptx_phy.c dcp/system_ep.c atc_phy.c dpxbar.c sio.c
OBJS = $(patsubst %.c,$(ARCH)/%.o,$(SRCS))
TASK = $(TARGET_DIR)/drivers/$(HW)/displayd

$(TASK): $(OBJS) $(BUILD_DIR)/lib/libewoksys.a $(BUILD_DIR)/lib/libdisplayd.a $(BUILD_DIR)/lib/libgraph.a
	$(LD) -Ttext=100 $(OBJS) -o $(TASK) $(LDFLAGS) -ldisplayd $(EWOK_LIB_GRAPH) -ltinyjson $(EWOK_LIBC)

$(ARCH)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(OBJS:.o=.d) $(TASK)

.PHONY: clean
