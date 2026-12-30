# Apple M4 MacBook Pro kernel build.
KERNEL_DIR := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
include config.mk

LDS = mkos.lds.S

CFLAGS += -I../include

OS_IMG = kernel$(KERNEL_VARIANT).bin
OS_ELF = kernel$(KERNEL_VARIANT).elf

# Direct-map VA window (not a RAM cap): covers the real DRAM span above 1TiB
# with headroom; actual allocable top comes from the UEFI memory map.
ifeq ($(TEST_QEMU),1)
ARCH_CFLAGS = -Wa,-march=armv8-a -DMAX_USABLE_MEM_SIZE='(1ull*GB)'
else
ARCH_CFLAGS = -Wa,-march=armv8-a -DMAX_USABLE_MEM_SIZE='(16ull*GB)'
endif

ifeq ($(ewokos),)
ewokos := $(shell cd $(KERNEL_DIR)/../../../.. && pwd)
endif
EWOKOS_ROOT_DIR = $(ewokos)
FINAL_SYS_DIR = ../system

ARCH_LD_FLAGS = --defsym=start_address=$(LOAD_ADDRESS)
ifeq ($(PAGE_SIZE),16k)
ARCH_LD_FLAGS += --defsym=page_align_size=0x4000
else ifeq ($(PAGE_SIZE),64k)
ARCH_LD_FLAGS += --defsym=page_align_size=0x10000
else
ARCH_LD_FLAGS += --defsym=page_align_size=0x1000
endif

include make.bsp
include $(EWOKOS_ROOT_DIR)/kernel/platform/${ARCH}/make.rule

ARCH_LD_FLAGS += --defsym=phys_base=$(RAM_BASE)

.PHONY: all asm run clean

all: $(OS_IMG)

asm:
	$(OBJDUMP) -D $(OS_ELF) > kernel.asm

run:
	@echo "Apple M4 MacBook Pro is a real board: deploy via the EFI loader on the ESP."
