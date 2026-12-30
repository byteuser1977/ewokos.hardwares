/* SPDX-License-Identifier: GPL-2.0-only */
/* gaokun3 / SC8280XP Iris VPU fixed physical windows and register helpers. */
#ifndef GAOKUN_VPU_HW_H
#define GAOKUN_VPU_HW_H

#include <stdint.h>

#define VPU_PA          0x0aa00000ULL
#define VPU_SIZE        0x00100000U
#define VIDEOCC_PA      0x0abf0000ULL
#define VIDEOCC_SIZE    0x00010000U
#define GCC_PA          0x00100000ULL
#define GCC_SIZE        0x00100000U
#define APPS_SMMU_PA    0x15000000ULL
#define APPS_SMMU_SIZE  0x00100000U
#define RSC_PA          0x18220000ULL
#define RSC_SIZE        0x00010000U
#define CMDDB_PA        0x80860000ULL
#define CMDDB_SIZE      0x00020000U
#define VPU_FW_PA       0x86700000ULL
#define VPU_FW_SIZE     0x00500000U

/* Fixed virtual addresses in the vpu.drv address space. */
#define VPU_VA          0x5d000000ULL
#define VIDEOCC_VA      0x5d100000ULL
#define GCC_VA          0x5d200000ULL
#define RSC_VA          0x5d300000ULL
#define CMDDB_VA        0x5d400000ULL
#define VPU_FW_VA       0x5d500000ULL
#define APPS_SMMU_VA    0x5341000000ULL

int vpu_hw_map(void);

uint32_t vpu_reg_rd(uintptr_t base, unsigned offset);
void vpu_reg_wr(uintptr_t base, unsigned offset, uint32_t value);
uint64_t vpu_reg_rd64(uintptr_t base, unsigned offset);
void vpu_reg_wr64(uintptr_t base, unsigned offset, uint64_t value);

static inline uint32_t vpu_rd(unsigned offset)
{
	return vpu_reg_rd(VPU_VA, offset);
}
static inline void vpu_wr(unsigned offset, uint32_t value)
{
	vpu_reg_wr(VPU_VA, offset, value);
}
static inline uint32_t vpu_cc_rd(unsigned offset)
{
	return vpu_reg_rd(VIDEOCC_VA, offset);
}
static inline void vpu_cc_wr(unsigned offset, uint32_t value)
{
	vpu_reg_wr(VIDEOCC_VA, offset, value);
}
static inline uint32_t vpu_gcc_rd(unsigned offset)
{
	return vpu_reg_rd(GCC_VA, offset);
}
static inline void vpu_gcc_wr(unsigned offset, uint32_t value)
{
	vpu_reg_wr(GCC_VA, offset, value);
}

void vpu_mb(void);
void vpu_delay_us(unsigned us);
uint64_t vpu_now_ns(void);

#endif /* GAOKUN_VPU_HW_H */
