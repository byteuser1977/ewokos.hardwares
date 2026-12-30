/* SPDX-License-Identifier: GPL-2.0-only */
#include "vpu_hw.h"

#include "vpu_os.h"

static int hw_map(uint64_t va, uint64_t pa, uint32_t size)
{
	return vpu_map_physical(va, pa, size);
}

uint32_t vpu_reg_rd(uintptr_t base, unsigned offset)
{
	uint32_t value = *(volatile uint32_t *)(base + offset);

	__asm__ volatile("dmb oshld" ::: "memory");
	return value;
}

void vpu_reg_wr(uintptr_t base, unsigned offset, uint32_t value)
{
	__asm__ volatile("dmb oshst" ::: "memory");
	*(volatile uint32_t *)(base + offset) = value;
	__asm__ volatile("dsb sy" ::: "memory");
}

uint64_t vpu_reg_rd64(uintptr_t base, unsigned offset)
{
	uint64_t value = *(volatile uint64_t *)(base + offset);

	__asm__ volatile("dmb oshld" ::: "memory");
	return value;
}

void vpu_reg_wr64(uintptr_t base, unsigned offset, uint64_t value)
{
	__asm__ volatile("dmb oshst" ::: "memory");
	*(volatile uint64_t *)(base + offset) = value;
	__asm__ volatile("dsb sy" ::: "memory");
}

void vpu_mb(void)
{
	__asm__ volatile("dsb sy" ::: "memory");
}

static uint64_t fine_cnt(void)
{
	uint64_t v;

	__asm__ volatile("isb; mrs %0, CNTVCT_EL0" : "=r"(v) :: "memory");
	return v;
}

static uint64_t fine_hz(void)
{
	static uint64_t hz;

	if (hz == 0)
		__asm__ volatile("mrs %0, CNTFRQ_EL0" : "=r"(hz));
	return hz;
}

void vpu_delay_us(unsigned us)
{
	uint64_t ticks;
	uint64_t start;

	if (us > 200U) {
		OSSelfNanoSleep((uint64_t)us * 1000ULL);
		return;
	}
	ticks = (uint64_t)us * fine_hz() / 1000000ULL;
	start = fine_cnt();
	while (fine_cnt() - start < ticks)
		;
}


int vpu_hw_map(void)
{
	static int mapped;

	if (mapped)
		return 0;
	if (hw_map(VPU_VA, VPU_PA, VPU_SIZE) != 0 ||
	    hw_map(VIDEOCC_VA, VIDEOCC_PA, VIDEOCC_SIZE) != 0 ||
	    hw_map(GCC_VA, GCC_PA, GCC_SIZE) != 0 ||
	    hw_map(RSC_VA, RSC_PA, RSC_SIZE) != 0 ||
	    hw_map(CMDDB_VA, CMDDB_PA, CMDDB_SIZE) != 0 ||
	    hw_map(APPS_SMMU_VA, APPS_SMMU_PA, APPS_SMMU_SIZE) != 0) {
		log_error("vpu: MMIO map failed\n");
		return -1;
	}
	mapped = 1;
	return 0;
}
