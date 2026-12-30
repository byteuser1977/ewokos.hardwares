#----- Apple M4 MacBook Pro (14-inch, Mac16,1 / J604AP / T8132) -----
ARCH        = aarch64
ARCH_VER    = v8

# The machine boots through U-Boot EFI (m1n1 + gravity) -> BOOTAA64.EFI.
# The loader copies KERNEL.BIN to APPLE_M4_KERNEL_PHYS and jumps to its first
# byte. .init is linked at the same physical address and the high-half VMA
# offset follows RAM_BASE (phy_offset).
ifeq ($(TEST_QEMU),1)
LOAD_ADDRESS = 0x48080000
RAM_BASE     = 0x40000000
CFLAGS += -DAPPLE_M4_QEMU_TEST
else
LOAD_ADDRESS = 0x10011384000
RAM_BASE     = 0x10001384000
endif

# No QEMU machine model for Apple silicon; name only produces a clear error.
QEMU_MACHINE = apple-m4

# Real-board kernel defaults to 10-core SMP (kernel.bin); `make SMP=no` still
# produces the single-core kernel_up.bin variant in macbookpro.m4_up.  The offline QEMU
# validation variant keeps the UP build unless explicitly overridden.
ifeq ($(TEST_QEMU),1)
SMP=no
endif
ifeq ($(SMP),)
SMP=yes
endif
CFLAGS += -DAPPLE_M4_BOARD
CFLAGS += -DAPPLE_M4_LOAD_ADDRESS=$(LOAD_ADDRESS)
ifeq ($(TEST_QEMU),1)
MACHINE = macbookpro.m4_qemu
KERNEL_VARIANT = _qemu
else ifeq ($(SMP),no)
MACHINE = macbookpro.m4_up
KERNEL_VARIANT = _up
else
MACHINE = macbookpro.m4
KERNEL_VARIANT =
endif

# Apple silicon runs Linux with 16K pages; EwokOS uses the same granule.
PAGE_SIZE=16k
