include ../../make.inc
SYS_DIR=$(ewokos)/system
include $(SYS_DIR)/platform/$(ARCH)/make.rule

BUILD_DIR = $(SYS_DIR)/build_$(ARCH)/$(HW)
TARGET_DIR = $(BUILD_DIR)

CFLAGS += -I $(SYS_DIR)/basic/libc/libewoksys/ewoksys/include \
	-I $(MAKEINC_DIR)/../include \
	-I include -I $(BUILD_DIR)/include -std=gnu11

LIB_AGX_OBJS = $(ARCH)/src/agx_boot.o
AGX = $(TARGET_DIR)/lib/libagx.a

$(AGX): $(LIB_AGX_OBJS)
	@mkdir -p $(TARGET_DIR)/lib
	$(AR) rcs $(AGX) $(LIB_AGX_OBJS)
	mkdir -p $(TARGET_DIR)/include
	cp -r include/* $(TARGET_DIR)/include

$(ARCH)/src/agx_boot.o: src/agx_boot.c src/agx_boot_blobs.h \
		src/agx_shaders_gen.h src/agx_fs_shaders_gen.h \
		src/agx_kllm_shaders_gen.h include/agx/agx.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(LIB_AGX_OBJS)
	rm -f $(AGX)

.PHONY: clean
