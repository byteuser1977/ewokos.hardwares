/* SPDX-License-Identifier: GPL-2.0-only */
/* PAS id 9 firmware authentication over the ewokos VPU platform-control door.
 *
 * The reference gaokun-vpu driver issues the raw SCM calls through its
 * secure-call capcall.  ewokos has no generic secure-call syscall, so the
 * same SCM sequence lives in kernel/bsp/vpu_pas.c behind narrow
 * SYS_PLATFORM_CTL ops: QUERY -> INIT(metadata) -> MEM(span) -> AUTH
 * (PAS_AUTH_AND_RESET + mem_protect_video_var).  Firmware staging stays
 * here, into the fixed pil_video_mem window mapped by vpu_hw_map().
 */
#include "vpu_fw.h"
#include "vpu_hw.h"

#include <string.h>
#include "vpu_os.h"
#include <qcom8gen3_vpu_pas.h>

#define VPU_METADATA_MAX   (64U * 1024U)

static uint64_t vpu_ctl(uint64_t op, uint64_t arg, uint64_t size)
{
	return syscall3(SYS_PLATFORM_CTL, op, arg, size);
}

int vpu_fw_scm_load(const uint8_t *image, uint32_t bytes,
		    const struct vpu_fw_info *info, volatile uint8_t *fw_va)
{
	uint32_t meta_bytes;
	uint64_t mdma = 0, mva = 0, mpa = 0;
	int rc = -1;
	unsigned i;
	uint64_t ret;

	if (image == NULL || info == NULL || fw_va == NULL)
		return -1;
	if (!info->relocate || info->span > VPU_FW_SIZE ||
	    info->header_bytes + info->hash_bytes > VPU_METADATA_MAX)
		return -1;

	ret = vpu_ctl(QCOM8GEN3_VPU_PAS_QUERY, 0, 0);
	if ((int64_t)ret != (int64_t)QCOM8GEN3_VPU_ABI) {
		log_error("vpu: kernel has no VPU PAS ABI (ret=%llx)\n",
			  (unsigned long long)ret);
		return -1;
	}

	meta_bytes = (info->header_bytes + info->hash_bytes + 4095U) & ~4095U;
	mdma = vpu_dma_alloc(meta_bytes);
	if (mdma == 0)
		return -1;
	mva = (uint64_t)(uintptr_t)vpu_dma_va(mdma);
	mpa = vpu_dma_pa(mdma);
	if (!mva || !mpa) {
		vpu_dma_free(mdma);
		return -1;
	}
	memset((void *)(uintptr_t)mva, 0, meta_bytes);
	if (vpu_fw_metadata((uint8_t *)(uintptr_t)mva, image, bytes, info) < 0)
		goto out;
	/* dma_alloc() memory is non-cacheable on ewokos; no cache flush needed. */

	ret = vpu_ctl(QCOM8GEN3_VPU_PAS_INIT, mpa,
		      info->header_bytes + info->hash_bytes);
	if ((int64_t)ret != 0) {
		log_error("vpu: PAS init image failed (ret=%lld)\n", (long long)ret);
		goto out;
	}
	ret = vpu_ctl(QCOM8GEN3_VPU_PAS_MEM, info->span, 0);
	if ((int64_t)ret != 0) {
		log_error("vpu: PAS mem setup failed (ret=%lld)\n", (long long)ret);
		goto out;
	}

	for (i = 0; i < VPU_FW_SIZE; i++)
		fw_va[i] = 0;
	if (vpu_fw_stage(fw_va, image, bytes, info) != 0) {
		log_error("vpu: firmware segment staging failed\n");
		goto out;
	}
	__asm__ volatile("dsb sy" ::: "memory");

	ret = vpu_ctl(QCOM8GEN3_VPU_PAS_AUTH, 0, 0);
	if ((int64_t)ret != 0) {
		log_error("vpu: PAS auth and reset failed (ret=%lld)\n",
			  (long long)ret);
		goto out;
	}
	rc = 0;
out:
	if (mdma != 0)
		vpu_dma_free(mdma);
	return rc;
}
