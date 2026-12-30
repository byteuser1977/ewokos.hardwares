/* SPDX-License-Identifier: GPL-2.0-only */
/* apps_smmu stage-1 CB for the VFE3 RDI write master; CAM_SLOTS contiguous frame buffers at fixed
 * IOVAs. */
#ifndef GAOKUN_CAMERA_CAM_SMMU_H
#define GAOKUN_CAMERA_CAM_SMMU_H

#include <stdint.h>

#define CAM_SLOTS 4U

int cam_smmu_acquire(uint32_t frame_bytes);
void cam_smmu_release(void);

uint64_t cam_smmu_frame_pa(unsigned slot);
uint64_t cam_smmu_frame_iova(unsigned slot);
void* cam_smmu_frame_va(unsigned slot);
void cam_smmu_dump_fault(void);
void cam_smmu_scan_faults(void);

#endif /* GAOKUN_CAMERA_CAM_SMMU_H */