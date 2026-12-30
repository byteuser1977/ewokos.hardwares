/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GAOKUN_VPU_CORE_H
#define GAOKUN_VPU_CORE_H

#include <stdint.h>

enum vpu_stage {
	VPU_STAGE_BOOT = 0,
	VPU_STAGE_MAPPED,
	VPU_STAGE_RAILS,
	VPU_STAGE_CLOCKS,
	VPU_STAGE_SMMU,
	VPU_STAGE_QUEUES,
	VPU_STAGE_FW_LOADED,
	VPU_STAGE_BOOTED,
	VPU_STAGE_READY,
	VPU_STAGE_FAILED,
};

int vpu_core_init(void);
int vpu_core_is_ready(void);
uint32_t vpu_core_get_stage(void);
const char *vpu_core_get_stage_name(void);
const char *vpu_core_get_firmware_version(void);
int vpu_core_session_probe(void);
/* HFI queue access for the decode path (single claim at a time). */
int vpu_core_claim_session(void);
void vpu_core_release_session(void);
int vpu_core_hfi_send(const void *pkt, uint32_t bytes);
int vpu_core_hfi_read(void *pkt, uint32_t cap, uint32_t *bytes);
void vpu_core_hfi_ack(void);

#endif /* GAOKUN_VPU_CORE_H */
