include ../../make.inc
SYS_DIR=$(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
CORE_DIR = $(ewokos)/projects/kuda/libs/kuda
OPS_DIR = $(CORE_DIR)/ops
BSP_LIB = $(BUILD_DIR)/lib/libkudabsp.a

CFLAGS += -I$(CORE_DIR)/include -I$(CORE_DIR)/src -Iinclude \
	-I$(OPS_DIR) -I../bsp/include -I$(BUILD_DIR)/include \
	-I$(SYS_DIR)/basic/libc/libewoksys/ewoksys/include

BSP_OBJS = $(ARCH)/src/backend.o $(ARCH)/src/image.o $(ARCH)/src/dgx_model.o
OPS_CU = $(wildcard $(OPS_DIR)/*.cu)
OPS_SIM_SRC = $(wildcard $(OPS_DIR)/sim_kernels.c $(OPS_DIR)/sim_perf.c)
OPS_OBJS = $(patsubst $(OPS_DIR)/%.cu,$(ARCH)/ops/%.o,$(OPS_CU)) \
	$(patsubst $(OPS_DIR)/%.c,$(ARCH)/ops/%.o,$(OPS_SIM_SRC))

all: core $(BSP_LIB)

core:
	$(MAKE) -C $(CORE_DIR) ARCH=$(ARCH) HW=$(HW)

$(BSP_LIB): $(BSP_OBJS) $(OPS_OBJS)
	@mkdir -p $(dir $@)
	rm -f $@
	$(AR) rcs $@ $(BSP_OBJS) $(OPS_OBJS)

$(ARCH)/src/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(ARCH)/ops/%.o: $(OPS_DIR)/%.cu
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DKUDA_SIM -x c -c $< -o $@

$(ARCH)/ops/%.o: $(OPS_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DKUDA_SIM -c $< -o $@

clean:
	rm -rf $(ARCH)
	rm -f $(BSP_LIB)
	$(MAKE) -C $(CORE_DIR) ARCH=$(ARCH) HW=$(HW) clean

.PHONY: all clean core
