/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GAOKUN_VPU_SMMU_H
#define GAOKUN_VPU_SMMU_H

#include <stdint.h>

/* One app_smmu context bank for the VPU SID 0x2a00 (non-secure traffic). */
int vpu_smmu_init(void);
int vpu_smmu_map(uint32_t iova, uint64_t pa, uint32_t size);
void vpu_smmu_dump_fault(void);

#endif /* GAOKUN_VPU_SMMU_H */
