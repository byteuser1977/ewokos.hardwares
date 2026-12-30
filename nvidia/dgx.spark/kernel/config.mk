#----- NVIDIA DGX Spark (GB10 Grace Blackwell Superchip, aarch64) -----
ARCH        = aarch64
ARCH_VER    = v8

# The board boots through its AMI UEFI firmware (ACPI hand-off, no usable
# device tree).  ../efi/BOOTAA64.EFI places the kernel at this physical
# address and jumps to its first byte; the kernel is linked with .init at the
# same physical address and with its high-half VMA offset by RAM_BASE.
#
# RAM base 0x80000000 is the standard ARM64 layout (2GiB low MMIO gap holds
# the UART at 0x16A00000 and the 32-bit PCIe windows); the loader still reads
# the real size from the UEFI memory map.  Verify against /proc/iomem (root)
# before trusting large-memory placement.
LOAD_ADDRESS = 0x80080000
RAM_BASE     = 0x80000000

QEMU_MACHINE = dgx.spark

#----multi core(SMP)------
# GB10 has 20 cores (10x Cortex-X925 + 10x Cortex-A725).  The core list is
# discovered from ACPI MADT (GICC MPIDR entries), so no per-board MPIDR table
# is compiled in.  `make SMP=no` produces kernel_up.bin in its own object
# directory (dgx.spark_up).

ifeq ($(SMP),)
SMP=yes
endif
ifeq ($(SMP),no)
MACHINE = dgx.spark_up
KERNEL_VARIANT = _up
else
MACHINE = dgx.spark
KERNEL_VARIANT =
endif

# 128 GiB unified LPDDR5x.  The direct-map / page-table sizing macros in
# mm/mmu.h default to 32 GiB on aarch64; raise the cap to the full 128 GiB
# physical span (the allocator still keeps only UEFI-usable RAM).
CFLAGS += -DMAX_USABLE_MEM_SIZE='(128ULL*1024*1024*1024)'

# GB10 supports 4K/16K/64K granules. 16K matches the other aarch64 ports
# (orin.nano/8gen3/raspi5) and keeps every early table/page computation
# identical to the proven Orin BSP.
PAGE_SIZE=16k
