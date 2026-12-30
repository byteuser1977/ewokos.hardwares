# EwokOS DGX Spark GPU RM/GSP bring-up build.
EWOKOS_ROOT ?= $(abspath $(CURDIR)/../../..)
# OpenRM 580 source tree (external, not vendored).  Override with NVSRC=...
NVSRC ?= $(abspath $(EWOKOS_ROOT)/../openrm580)
SDK_DIR ?= $(EWOKOS_ROOT)/system/build_aarch64/dgx.spark
ARCH ?= aarch64
CC = aarch64-none-elf-gcc
LD = aarch64-none-elf-ld

NVNV := $(NVSRC)/src/nvidia
NVCOMMON := $(NVSRC)/src/common
KUDA_SRC := $(EWOKOS_ROOT)/projects/kuda/libs/kuda/src

INCS := \
  -I $(CURDIR) -I $(KUDA_SRC) \
  -I $(SDK_DIR)/include -I ../../include -I ../include \
  -I shim/include -I shim/stubs \
  -I $(NVNV)/kernel/inc -I $(NVNV)/interface \
  -I $(NVCOMMON)/sdk/nvidia/inc -I $(NVCOMMON)/sdk/nvidia/inc/hw \
  -I $(NVNV)/arch/nvalloc/common/inc -I $(NVNV)/arch/nvalloc/common/inc/gsp \
  -I $(NVNV)/arch/nvalloc/common/inc/deprecated \
  -I $(NVNV)/arch/nvalloc/unix/include \
  -I $(NVNV)/inc -I $(NVNV)/inc/os \
  -I $(NVCOMMON)/shared/inc -I $(NVCOMMON)/shared/msgq/inc -I $(NVCOMMON)/inc \
  -I $(NVCOMMON)/uproc/os/libos-v2.0.0/include -I $(NVCOMMON)/uproc/os/common/include \
  -I $(NVCOMMON)/inc/swref -I $(NVCOMMON)/inc/swref/published \
  -I $(NVNV)/generated \
  -I $(NVCOMMON)/nvswitch/kernel/inc -I $(NVCOMMON)/nvswitch/interface \
  -I $(NVCOMMON)/nvswitch/common/inc/ -I $(NVCOMMON)/inc/displayport \
  -I $(NVCOMMON)/nvlink/interface/ -I $(NVCOMMON)/nvlink/inband/interface \
  -I $(NVNV)/src/mm/uvm/interface -I $(NVNV)/inc/libraries \
  -I $(NVNV)/src/libraries -I $(NVNV)/inc/kernel

PORTDEFS := \
  -DLOCK_VAL_ENABLED=0 -DPORT_ATOMIC_64_BIT_SUPPORTED=1 \
  -DPORT_IS_KERNEL_BUILD=1 -DPORT_IS_CHECKED_BUILD=0 \
  -DPORT_MODULE_atomic=1 -DPORT_MODULE_core=1 -DPORT_MODULE_cpu=1 \
  -DPORT_MODULE_crypto=1 -DPORT_MODULE_debug=1 -DPORT_MODULE_memory=1 \
  -DPORT_MODULE_safe=1 -DPORT_MODULE_string=1 -DPORT_MODULE_sync=1 \
  -DPORT_MODULE_thread=1 -DPORT_MODULE_time=0 -DPORT_MODULE_util=1 \
  -DPORT_MODULE_example=0 -DPORT_MODULE_mmio=0 \
  -DRS_STANDALONE=0 -DRS_STANDALONE_TEST=0 -DRS_COMPATABILITY_MODE=1 \
  -DRS_PROVIDES_API_STATE=0 -DNV_CONTAINERS_NO_TEMPLATES \
  -DINCLUDE_NVLINK_LIB -DINCLUDE_NVSWITCH_LIB \
  -DNV_PRINTF_STRINGS_ALLOWED=1 -DNV_ASSERT_FAILED_USES_STRINGS=1 \
  -DPORT_ASSERT_FAILED_USES_STRINGS=1

CFLAGS := -include $(NVCOMMON)/sdk/nvidia/inc/cpuopsys.h $(INCS) \
  -DNV_LINUX -DNV_UNIX -DNV_AARCH64 -DNV_ARCH_BITS=64 -D__linux__ -D__unix__ \
  -D__ewokos__=1 $(PORTDEFS) \
  -ffreestanding -fno-stack-protector -fno-common -mgeneral-regs-only \
  -march=armv8-a -mstrict-align -fno-pic -fno-builtin \
  -D_LANGUAGE_C -D__NO_CTYPE -DNVRM \
  -std=gnu11 -Wall -Wno-unused-parameter -Wno-implicit-function-declaration -O2

SRCS := \
  host_ewokos.c gpuinit_main.c \
  $(wildcard shim/os/os_*.c) \
  $(wildcard shim/glue/gpuos_*.c) \
  $(wildcard shim/stubs/stubs_*.c) shim/stubs/stub_support.c

OBJS := $(patsubst %.c,build/%.o,$(SRCS)) build/cubin.o

all: build/gpuinit

build/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

build/cubin.o: $(KUDA_SRC)/cubin.c
	@mkdir -p build
	$(CC) $(CFLAGS) -c $< -o $@

build/gpuinit: $(OBJS) nv-kernel-aarch64.o
	@mkdir -p build
	$(LD) -Ttext=100 $(OBJS) nv-kernel-aarch64.o -o $@ \
	  -L $(SDK_DIR)/lib --start-group -lewoksys -lc -lgloss -lopenlibm --end-group \
	  $(shell $(CC) -print-libgcc-file-name)

clean:
	rm -rf build build/gpuinit
