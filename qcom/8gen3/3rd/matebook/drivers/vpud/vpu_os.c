/* SPDX-License-Identifier: GPL-2.0-only */
/* ewokos glue for the gaokun3 Iris VPU driver. */
#include "vpu_os.h"

#include <ewoksys/vfs.h>

uint64_t vpu_dma_alloc(uint32_t bytes)
{
	ewokos_addr_t va = dma_alloc(bytes);

	if (va == 0)
		return 0;
	if (dma_phy_addr(va) == 0) {
		dma_free(va);
		return 0;
	}
	return (uint64_t)va;
}

void *vpu_dma_va(uint64_t handle)
{
	return (void *)(uintptr_t)handle;
}

uint64_t vpu_dma_pa(uint64_t handle)
{
	return (uint64_t)dma_phy_addr((ewokos_addr_t)handle);
}

void vpu_dma_free(uint64_t handle)
{
	if (handle != 0)
		dma_free((ewokos_addr_t)handle);
}

int vpu_map_physical(uint64_t va, uint64_t pa, uint32_t size)
{
	ewokos_addr_t ret = syscall3(SYS_MEM_MAP, (ewokos_addr_t)va,
	                             (ewokos_addr_t)pa, (ewokos_addr_t)size);

	return ret == (ewokos_addr_t)va ? 0 : -1;
}

uint8_t *vpu_read_file(const char *path, uint32_t *size)
{
	int sz = 0;
	uint8_t *buf = vfs_readfile(path, &sz);

	if (buf == NULL || sz <= 0) {
		if (buf != NULL)
			free(buf);
		return NULL;
	}
	*size = (uint32_t)sz;
	return buf;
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

uint64_t vpu_now_ns(void)
{
	uint64_t hz = fine_hz();

	if (hz == 0)
		return 0;
	return fine_cnt() * 1000000000ULL / hz;
}
