/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GAOKUN_VPU_FW_H
#define GAOKUN_VPU_FW_H

#include <stdint.h>

/* qcom_mdt_load() inputs for the single signed Xtensa MBN. */
struct vpu_fw_info {
	uint32_t min_address;
	uint32_t max_address;
	uint32_t span;
	uint32_t header_bytes;
	uint32_t hash_offset;
	uint32_t hash_bytes;
	uint32_t phoff;
	uint32_t phnum;
	uint32_t relocate;
};

int vpu_fw_parse(const uint8_t *image, uint32_t bytes, struct vpu_fw_info *out);
int vpu_fw_metadata(uint8_t *dst, const uint8_t *image, uint32_t bytes,
		    const struct vpu_fw_info *info);
int vpu_fw_stage(volatile uint8_t *dst, const uint8_t *image, uint32_t bytes,
		 const struct vpu_fw_info *info);

/* Load through SCM PAS id 9 into the already-mapped VPU_FW_VA window. */
int vpu_fw_scm_load(const uint8_t *image, uint32_t bytes,
		    const struct vpu_fw_info *info, volatile uint8_t *fw_va);

#endif /* GAOKUN_VPU_FW_H */
