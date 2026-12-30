/* SPDX-License-Identifier: GPL-2.0-only */
/* ewokos glue for the gaokun3 Iris VPU driver (ported from gaokun-vpu). */
#ifndef GAOKUN_VPU_OS_H
#define GAOKUN_VPU_OS_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ewoksys/klog.h>
#include <ewoksys/dma.h>
#include <ewoksys/syscall.h>
#include <syscalls.h>

/* ewokos has one klog channel; the reference split info/warn/error. */
#define log_info(...)  slog(__VA_ARGS__)
#define log_warn(...)  slog(__VA_ARGS__)
#define log_error(...) slog(__VA_ARGS__)

static inline void OSSelfNanoSleep(uint64_t ns)
{
	usleep((useconds_t)(ns / 1000ULL));
}

/* dma_alloc() memory is non-cacheable on ewokos: no CPU cache maintenance. */
static inline void OSSysCtrlCleanCache(void *va, uint32_t bytes)
{
	(void)va;
	(void)bytes;
}

/* ewokos dma_alloc() returns the CPU-visible mapping; its value is also the
 * handle passed back to dma_free/dma_phy_addr.  The reference kept a separate
 * systemd shm reference. */
uint64_t vpu_dma_alloc(uint32_t bytes);
void    *vpu_dma_va(uint64_t handle);
uint64_t vpu_dma_pa(uint64_t handle);
void     vpu_dma_free(uint64_t handle);

int       vpu_map_physical(uint64_t va, uint64_t pa, uint32_t size);
uint8_t  *vpu_read_file(const char *path, uint32_t *size);
uint64_t  vpu_now_ns(void);

#endif /* GAOKUN_VPU_OS_H */
