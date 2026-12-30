/* Restricted QCOM8GEN3 Iris VPU (SC8280XP videocc + iris, PAS id 9)
 * platform-control ABI.
 *
 * This is the kernel-side door for the VPU firmware authentication: the same
 * narrow model as qcom8gen3_gpu_pas.h / qcom8gen3_adsp_pas.h.  The caller can
 * ask for the ABI, hand the kernel an owned DMA buffer with the MDT metadata,
 * set the fixed pil_video_mem carveout span, authenticate/reset the VPU and
 * run the post-auth mem_protect_video_var call.  No caller-selected SMC
 * function, PAS id or destination address is accepted.
 *
 * The firmware image itself is staged by the userspace driver into the
 * 5 MiB pil_video_mem window at QCOM8GEN3_VPU_FW_PA (mapped with SYS_MEM_MAP),
 * exactly like the reference gaokun-vpu driver.
 */
#ifndef QCOM8GEN3_VPU_PAS_H
#define QCOM8GEN3_VPU_PAS_H

#include <stdint.h>

#define QCOM8GEN3_VPU_ABI_BASE 0x51385600u
#define QCOM8GEN3_VPU_ABI      0x51385601u

/* op codes: arg, size */
#define QCOM8GEN3_VPU_PAS_QUERY  (QCOM8GEN3_VPU_ABI_BASE + 0x00u) /* 0, 0 -> ABI */
#define QCOM8GEN3_VPU_PAS_INIT   (QCOM8GEN3_VPU_ABI_BASE + 0x01u) /* owned DMA PA (metadata), bytes */
#define QCOM8GEN3_VPU_PAS_MEM    (QCOM8GEN3_VPU_ABI_BASE + 0x02u) /* span bytes, 0 */
#define QCOM8GEN3_VPU_PAS_AUTH   (QCOM8GEN3_VPU_ABI_BASE + 0x03u) /* 0, 0 */
#define QCOM8GEN3_VPU_PAS_STATUS (QCOM8GEN3_VPU_ABI_BASE + 0x04u) /* 0, 0 -> state bits */
#define QCOM8GEN3_VPU_PAS_STOP   (QCOM8GEN3_VPU_ABI_BASE + 0x05u) /* 0, 0 */

/* PAS id 9 and the pil_video_mem carveout from the gaokun3 DTB. */
#define QCOM8GEN3_VPU_PAS_ID     9u
#define QCOM8GEN3_VPU_FW_PA      0x86700000ULL
#define QCOM8GEN3_VPU_FW_SPAN    0x00500000ULL

/* QCOM8GEN3_VPU_PAS_STATUS bits: PAS_AUTH_AND_RESET succeeded. */
#define QCOM8GEN3_VPU_STATE_BOOTED (1u << 0)

#define QCOM8GEN3_VPU_PAS_BUSY        (-1211)
#define QCOM8GEN3_VPU_PAS_UNSUPPORTED (-1212)
#define QCOM8GEN3_VPU_PAS_INVALID     (-1213)
#define QCOM8GEN3_VPU_PAS_FAILED      (-1214)
#define QCOM8GEN3_VPU_PAS_ERR_INIT      (-1215)  /* PAS_INIT_IMAGE failed */
#define QCOM8GEN3_VPU_PAS_ERR_MEM       (-1216)  /* PAS_MEM_SETUP failed */
#define QCOM8GEN3_VPU_PAS_ERR_AUTH      (-1217)  /* PAS_AUTH_AND_RESET failed */
#define QCOM8GEN3_VPU_PAS_ERR_VIDEO_VAR (-1218)  /* mem_protect_video_var failed */

uint64_t platform_control_vpu(uint64_t op, uint64_t arg, uint64_t size);

#endif /* QCOM8GEN3_VPU_PAS_H */
