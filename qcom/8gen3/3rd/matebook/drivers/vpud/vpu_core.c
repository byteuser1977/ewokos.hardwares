/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * SC8280XP Iris VPU bring-up, first slice:
 *   MMIO -> RPMh -> videocc/PLL/clocks -> app_smmu stream 0x2a00 ->
 *   HFI Gen1 queues -> SCM PAS id 9 -> firmware boot -> HFI SYS_INIT and
 *   HFI_PROPERTY_SYS_IMAGE_VERSION.
 *
 * No V4L2 layers are reproduced here; the HFI subset is the one needed to
 * prove that the signed Xtensa firmware runs under TranquilOS.
 */
#include "vpu_core.h"
#include "vpu_clock.h"
#include "vpu_fw.h"
#include "vpu_hfi.h"
#include "vpu_hw.h"
#include "vpu_rails.h"
#include "vpu_smmu.h"

#include <stdlib.h>
#include <string.h>
#include "vpu_os.h"

#define VPU_FIRMWARE_PATH "/etc/firmware/video/qcvss8280.mbn"

#define VPU_HFI_IOVA  0x30000000U
#define VPU_SFR_IOVA  0x30400000U

#define CPU_BASE_OFFS                        0x000a0000U
#define CPU_CS_A2HSOFTINTCLR                 (CPU_BASE_OFFS + 0x1cU)
#define CPU_CS_H2XSOFTINTEN                  (CPU_BASE_OFFS + 0x148U)
#define CPU_IC_SOFTINT                       (CPU_BASE_OFFS + 0x150U)
#define CPU_CS_AHB_BRIDGE_SYNC_RESET         (CPU_BASE_OFFS + 0x160U)
#define CPU_CS_X2RPMH                        (CPU_BASE_OFFS + 0x168U)
#define CPU_CS_BASE_OFFS                     CPU_BASE_OFFS
#define CTRL_INIT                            (CPU_CS_BASE_OFFS + 0x48U)
#define CTRL_STATUS                          (CPU_CS_BASE_OFFS + 0x4cU)
#define CTRL_ERROR_STATUS__M                 0xfeU
#define CTRL_STATUS_PC_READY                 0x100U
#define CTRL_INIT_IDLE_MSG_BMSK              0x40000000U
#define QTBL_INFO                            (CPU_CS_BASE_OFFS + 0x50U)
#define QTBL_ENABLE                          1U
#define QTBL_ADDR                            (CPU_CS_BASE_OFFS + 0x54U)
#define CPU_CS_SCIACMDARG3                   (CPU_CS_BASE_OFFS + 0x58U)
#define SFR_ADDR                             (CPU_CS_BASE_OFFS + 0x5cU)
#define UC_REGION_ADDR                       (CPU_CS_BASE_OFFS + 0x64U)
#define UC_REGION_SIZE                       (CPU_CS_BASE_OFFS + 0x68U)
#define WRAPPER_INTR_STATUS                  0x000b000cU
#define WRAPPER_INTR_MASK                    0x000b0010U
#define WRAPPER_INTR_STATUS_A2H_BMSK         (1U << 2)
#define WRAPPER_INTR_MASK_A2HWD_BMSK          (1U << 3)
#define WRAPPER_INTR_MASK_A2HCPU_BMSK        (1U << 2)
#define WRAPPER_CORE_CLOCK_CONFIG            0x000b0088U

#define CORE_BRIDGE_SW_RESET                 (1U << 0)
#define CORE_BRIDGE_HW_RESET_DISABLE         (1U << 1)

#define VPU_SYS_RESPONSE_TIMEOUT_NS  (2000ULL * 1000ULL * 1000ULL)

struct vpu_core {
	unsigned attempted, ready;
	unsigned session_busy;
	uint32_t stage;
	char firmware_version[64];
	struct vpu_hfi_queues hfi;
	uint64_t queue_ref, queue_pa, queue_bytes;
	void *queue_va;
	uint64_t sfr_ref, sfr_pa;
	void *sfr_va;
};

static struct vpu_core core = { .stage = VPU_STAGE_BOOT };

static const char *const stage_names[] = {
	"boot", "mapped", "rails", "clocks", "smmu", "queues",
	"fw-loaded", "booted", "ready", "failed",
};

uint32_t vpu_core_get_stage(void)
{
	return core.stage;
}

const char *vpu_core_get_stage_name(void)
{
	return core.stage < sizeof(stage_names) / sizeof(stage_names[0]) ?
		stage_names[core.stage] : "?";
}

int vpu_core_is_ready(void)
{
	return core.ready != 0;
}

const char *vpu_core_get_firmware_version(void)
{
	return core.firmware_version;
}

static void set_stage(uint32_t stage)
{
	core.stage = stage;
	log_info("vpu: stage=%s\n", vpu_core_get_stage_name());
}

static int map_fw_window(void)
{
	return vpu_map_physical(VPU_FW_VA, VPU_FW_PA, VPU_FW_SIZE);
}

static int alloc_region(uint64_t bytes, uint64_t *ref, void **va,
			uint64_t *pa)
{
	uint64_t r;

	if (bytes > 0xffffffffULL)
		return -1;
	r = vpu_dma_alloc((uint32_t)bytes);
	if (r == 0)
		return -1;
	*va = vpu_dma_va(r);
	*pa = vpu_dma_pa(r);
	*ref = r;
	if (*va == NULL || *pa == 0 || (*pa & 4095U)) {
		vpu_dma_free(r);
		*va = NULL;
		*pa = 0;
		*ref = 0;
		return -1;
	}
	return 0;
}

static void vpu_raise_interrupt(void)
{
	vpu_wr(CPU_IC_SOFTINT, 1U);
}

static void vpu_clear_interrupt(void);
static int vpu_send(const void *pkt, uint32_t bytes);

int vpu_core_claim_session(void)
{
	return __atomic_exchange_n(&core.session_busy, 1U, __ATOMIC_ACQ_REL);
}

void vpu_core_release_session(void)
{
	__atomic_store_n(&core.session_busy, 0U, __ATOMIC_RELEASE);
}

int vpu_core_hfi_send(const void *pkt, uint32_t bytes)
{
	return vpu_send(pkt, bytes);
}

int vpu_core_hfi_read(void *pkt, uint32_t cap, uint32_t *bytes)
{
	return vpu_hfi_read(&core.hfi, pkt, cap, bytes);
}

void vpu_core_hfi_ack(void)
{
	vpu_clear_interrupt();
}

static void vpu_clear_interrupt(void)
{
	uint32_t st = vpu_rd(WRAPPER_INTR_STATUS);
	uint32_t mask = WRAPPER_INTR_STATUS_A2H_BMSK |
		WRAPPER_INTR_MASK_A2HWD_BMSK | CTRL_INIT_IDLE_MSG_BMSK;

	if (st & mask)
		(void)st;
	vpu_wr(CPU_CS_A2HSOFTINTCLR, 1U);
}

static int vpu_send(const void *pkt, uint32_t bytes)
{
	int ret = vpu_hfi_write(&core.hfi, pkt, bytes);

	if (ret != 0) {
		log_error("vpu: HFI command queue write failed\n");
		return -1;
	}
	vpu_raise_interrupt();
	return 0;
}

static int vpu_boot_firmware(void)
{
	uint32_t ctrl_status = 0;
	unsigned count = 0;
	uint32_t uc_bytes = vpu_hfi_uc_region_bytes();

	/* iris_vpu_setup_ucregion_memory_map: addresses are 32-bit HFI values. */
	vpu_wr(UC_REGION_ADDR, VPU_HFI_IOVA);
	vpu_wr(UC_REGION_SIZE, uc_bytes);
	vpu_wr(QTBL_ADDR, VPU_HFI_IOVA);
	vpu_wr(QTBL_INFO, QTBL_ENABLE);
	vpu_wr(SFR_ADDR, VPU_SFR_IOVA);
	log_info("vpu: HFI region iova=%x size=%x sfr=%x\n",
		 VPU_HFI_IOVA, uc_bytes, VPU_SFR_IOVA);

	vpu_wr(CTRL_INIT, 1U);
	vpu_wr(CPU_CS_SCIACMDARG3, 1U);
	while (!ctrl_status && count < 1000U) {
		ctrl_status = vpu_rd(CTRL_STATUS);
		if ((ctrl_status & CTRL_ERROR_STATUS__M) == 0x4U) {
			log_error("vpu: invalid UC region setting (ctrl=%x)\n",
				  ctrl_status);
			return -1;
		}
		vpu_delay_us(50);
		count++;
	}
	if (count >= 1000U) {
		log_error("vpu: firmware boot timeout (ctrl=%x)\n", ctrl_status);
		return -1;
	}
	log_info("vpu: CTRL_STATUS=%x after %u polls\n", ctrl_status, count);

	vpu_wr(CPU_CS_H2XSOFTINTEN, 1U);
	vpu_wr(CPU_CS_X2RPMH, 0U);

	/* iris_vpu_set_hwmode: bridge reset dance, then let HW manage MVS0. */
	vpu_wr(CPU_CS_AHB_BRIDGE_SYNC_RESET,
	       CORE_BRIDGE_SW_RESET | CORE_BRIDGE_HW_RESET_DISABLE);
	vpu_wr(CPU_CS_AHB_BRIDGE_SYNC_RESET, CORE_BRIDGE_HW_RESET_DISABLE);
	vpu_wr(CPU_CS_AHB_BRIDGE_SYNC_RESET, 0U);
	vpu_clock_switch_to_hwmode();
	return 0;
}

static int wait_sys_init(void)
{
	uint8_t pkt[VPU_HFI_MAX_RESP_PKT_SIZE];
	uint32_t bytes = 0;
	uint64_t deadline = vpu_now_ns() + VPU_SYS_RESPONSE_TIMEOUT_NS;

	for (;;) {
		int r = vpu_hfi_read(&core.hfi, pkt, sizeof(pkt), &bytes);

		if (r > 0) {
			struct vpu_hfi_pkt_hdr *h = (void *)pkt;

			if (bytes >= 8 && h->pkt_type == VPU_HFI_MSG_SYS_INIT &&
			    bytes >= sizeof(struct vpu_hfi_msg_sys_init_done_pkt)) {
				struct vpu_hfi_msg_sys_init_done_pkt *p = (void *)pkt;
				if (p->error_type != 0) {
					log_error("vpu: SYS_INIT error=%x\n", p->error_type);
					return -1;
				}
				log_info("vpu: HFI SYS_INIT done (%u properties)\n",
					 p->num_properties);
				vpu_clear_interrupt();
				return 0;
			}
			log_warn("vpu: HFI msg while waiting SYS_INIT: type=%x size=%u\n",
				 h->pkt_type, h->size);
		} else if (r < 0) {
			log_error("vpu: malformed HFI message\n");
			return -1;
		}
		if (vpu_now_ns() >= deadline) {
			log_error("vpu: SYS_INIT response timeout\n");
			return -1;
		}
		OSSelfNanoSleep(200ULL * 1000ULL);
	}
}

static int wait_image_version(void)
{
	uint8_t pkt[VPU_HFI_MAX_RESP_PKT_SIZE];
	uint32_t bytes = 0;
	uint64_t deadline = vpu_now_ns() + VPU_SYS_RESPONSE_TIMEOUT_NS;

	for (;;) {
		int r = vpu_hfi_read(&core.hfi, pkt, sizeof(pkt), &bytes);

		if (r > 0) {
			struct vpu_hfi_pkt_hdr *h = (void *)pkt;

			if (bytes >= 16 && h->pkt_type == VPU_HFI_MSG_SYS_PROPERTY_INFO) {
				struct vpu_hfi_msg_sys_property_info_pkt *p = (void *)pkt;
				uint32_t n = h->size >= 16 ? h->size - 16 : 0;

				if (p->property == VPU_HFI_PROP_SYS_IMAGE_VERSION &&
				    n > 0) {
					if (n > sizeof(core.firmware_version) - 1)
						n = sizeof(core.firmware_version) - 1;
					memcpy(core.firmware_version, p->data, n);
					core.firmware_version[n] = 0;
					for (uint32_t i = 0; i < n; i++)
						if (core.firmware_version[i] == 0)
							core.firmware_version[i] = ' ';
					log_info("vpu: firmware version: %s\n",
						 core.firmware_version);
					vpu_clear_interrupt();
					return 0;
				}
			}
			log_warn("vpu: HFI msg while waiting version: type=%x size=%u\n",
				 h->pkt_type, h->size);
		} else if (r < 0) {
			return -1;
		}
		if (vpu_now_ns() >= deadline) {
			log_warn("vpu: image version response timeout\n");
			return -1;
		}
		OSSelfNanoSleep(200ULL * 1000ULL);
	}
}

static int wait_session_message(uint32_t expected_type, uint8_t *pkt,
				uint32_t *got_bytes, uint32_t cap)
{
	uint64_t deadline = vpu_now_ns() + VPU_SYS_RESPONSE_TIMEOUT_NS;

	for (;;) {
		uint32_t bytes = 0;
		int r = vpu_hfi_read(&core.hfi, pkt, cap, &bytes);

		if (r > 0) {
			struct vpu_hfi_pkt_hdr *h = (void *)pkt;

			if (bytes >= 8 && h->pkt_type == expected_type) {
				*got_bytes = bytes;
				vpu_clear_interrupt();
				return 0;
			}
			if (bytes >= sizeof(struct vpu_hfi_msg_event_notify_pkt) &&
			    h->pkt_type == VPU_HFI_MSG_EVENT_NOTIFY) {
				uint32_t *ev = (uint32_t *)(pkt + 12);
				log_warn("vpu: event notify id=%x data=%x,%x\n",
					 ev[0], ev[1], ev[2]);
			} else {
				log_warn("vpu: unexpected HFI message type=%x size=%u\n",
					 h->pkt_type, h->size);
			}
		} else if (r < 0) {
			log_error("vpu: malformed HFI message while waiting %x\n",
				  expected_type);
			return -1;
		}
		if (vpu_now_ns() >= deadline) {
			log_error("vpu: HFI message %x timeout\n", expected_type);
			return -1;
		}
		OSSelfNanoSleep(100ULL * 1000ULL);
	}
}

/*
 * Open and immediately close one H.264 decoder HFI session. This is a
 * diagnostic for the session-init part of the Gen1 protocol; no properties
 * or buffers are programmed and no H.264 data is decoded.
 */
int vpu_core_session_probe(void)
{
	uint8_t pkt[VPU_HFI_MAX_RESP_PKT_SIZE];
	struct vpu_hfi_msg_session_init_done_pkt *init;
	struct vpu_hfi_msg_session_hdr_pkt *hdr;
	uint32_t n, bytes = 0;
	int rc = -1;

	if (!core.ready)
		return -1;
	if (vpu_core_claim_session())
		return -1;

	n = vpu_hfi_build_session_init(pkt, sizeof(pkt), 1U,
				       VPU_HFI_SESSION_DEC, VPU_HFI_CODEC_H264);
	if (n == 0 || vpu_send(pkt, n) != 0)
		goto out;
	if (wait_session_message(VPU_HFI_MSG_SYS_SESSION_INIT, pkt, &bytes,
				 sizeof(pkt)) != 0)
		goto out;
	if (bytes < sizeof(*init)) {
		log_error("vpu: short session-init response (%u)\n", bytes);
		goto out;
	}
	init = (void *)pkt;
	if (init->shdr.error_type != 0) {
		log_error("vpu: session init error=%x\n", init->shdr.error_type);
		goto out;
	}
	log_info("vpu: HFI H.264 decoder session 1 opened (%u properties)\n",
		 init->num_properties);

	n = vpu_hfi_build_session_end(pkt, sizeof(pkt), 1U);
	if (n == 0 || vpu_send(pkt, n) != 0)
		goto out;
	if (wait_session_message(VPU_HFI_MSG_SYS_SESSION_END, pkt, &bytes,
				 sizeof(pkt)) != 0)
		goto out;
	if (bytes < sizeof(*hdr)) {
		log_error("vpu: short session-end response (%u)\n", bytes);
		goto out;
	}
	hdr = (void *)pkt;
	if (hdr->error_type != 0) {
		log_error("vpu: session end error=%x\n", hdr->error_type);
		goto out;
	}
	rc = 0;
out:
	vpu_core_release_session();
	return rc;
}

static int setup_hfi_queues(void)
{
	uint32_t queue_bytes = vpu_hfi_queue_region_bytes();

	if (alloc_region(queue_bytes, &core.queue_ref, &core.queue_va,
			 &core.queue_pa) != 0 ||
	    alloc_region(VPU_HFI_SFR_SIZE, &core.sfr_ref, &core.sfr_va,
			 &core.sfr_pa) != 0) {
		log_error("vpu: HFI DMA allocation failed\n");
		return -1;
	}
	/* HFI reads/writes use the SMMU IOVA (VPU_HFI_IOVA); the backing
	 * physical pages may live above 4 GiB. */
	log_info("vpu: HFI DMA queue pa=%llx bytes=%u sfr pa=%llx\n",
		 (unsigned long long)core.queue_pa, (unsigned)queue_bytes,
		 (unsigned long long)core.sfr_pa);
	if (vpu_smmu_map(VPU_HFI_IOVA, core.queue_pa, queue_bytes) != 0 ||
	    vpu_smmu_map(VPU_SFR_IOVA, core.sfr_pa, VPU_HFI_SFR_SIZE) != 0) {
		log_error("vpu: app_smmu map for HFI queues failed\n");
		return -1;
	}
	if (vpu_hfi_queues_init(&core.hfi, core.queue_va, queue_bytes,
				VPU_HFI_IOVA) != 0) {
		log_error("vpu: HFI queue table init failed\n");
		return -1;
	}
	*(volatile uint32_t *)core.sfr_va = VPU_HFI_SFR_SIZE;
	return 0;
}

int vpu_core_init(void)
{
	uint8_t *image = NULL;
	uint32_t image_bytes = 0;
	struct vpu_fw_info fw;
	uint8_t pkt[VPU_HFI_MAX_RESP_PKT_SIZE];
	uint32_t n;

	if (core.ready)
		return 0;
	if (core.attempted)
		return -1;
	core.attempted = 1;
	core.stage = VPU_STAGE_BOOT;

	if (vpu_hw_map() != 0 || map_fw_window() != 0) {
		log_error("vpu: MMIO/firmware window map failed\n");
		goto fail;
	}
	set_stage(VPU_STAGE_MAPPED);

	if (vpu_rails_init() != 0)
		log_warn("vpu: some RPMh votes failed, continuing\n");
	set_stage(VPU_STAGE_RAILS);

	if (vpu_clock_init() != 0) {
		log_error("vpu: videocc bring-up failed\n");
		goto fail;
	}
	set_stage(VPU_STAGE_CLOCKS);

	if (vpu_smmu_init() != 0) {
		log_error("vpu: apps_smmu setup failed\n");
		goto fail;
	}
	set_stage(VPU_STAGE_SMMU);

	if (setup_hfi_queues() != 0)
		goto fail;
	set_stage(VPU_STAGE_QUEUES);

	image = vpu_read_file(VPU_FIRMWARE_PATH, &image_bytes);
	if (image == NULL || image_bytes == 0 || image_bytes > 8U * 1024U * 1024U) {
		log_error("vpu: cannot read %s (%u bytes)\n", VPU_FIRMWARE_PATH,
			  (unsigned)image_bytes);
		goto fail;
	}
	if (vpu_fw_parse(image, (uint32_t)image_bytes, &fw) != 0) {
		log_error("vpu: qcvss8280 ELF validation failed\n");
		goto fail;
	}
	log_info("vpu: qcvss8280 elf entries=%u min=%x span=%x meta=%x+%x\n",
		 fw.phnum, fw.min_address, fw.span, fw.header_bytes, fw.hash_bytes);
	if (vpu_fw_scm_load(image, (uint32_t)image_bytes, &fw,
			    (volatile uint8_t *)(uintptr_t)VPU_FW_VA) != 0) {
		log_error("vpu: SCM/PAS firmware load failed\n");
		goto fail;
	}
	set_stage(VPU_STAGE_FW_LOADED);

	/* The wrapper's clock config preset and the A2H interrupt enables. */
	vpu_wr(WRAPPER_CORE_CLOCK_CONFIG, 0U);
	vpu_wr(WRAPPER_INTR_MASK,
	       vpu_rd(WRAPPER_INTR_MASK) &
	       ~(WRAPPER_INTR_MASK_A2HWD_BMSK | WRAPPER_INTR_MASK_A2HCPU_BMSK));

	if (vpu_boot_firmware() != 0)
		goto fail;
	set_stage(VPU_STAGE_BOOTED);

	n = vpu_hfi_build_sys_init(pkt, sizeof(pkt));
	if (n == 0 || vpu_send(pkt, n) != 0 || wait_sys_init() != 0)
		goto fail;

	n = vpu_hfi_build_sys_get_property(pkt, sizeof(pkt),
					   VPU_HFI_PROP_SYS_IMAGE_VERSION);
	if (n == 0 || vpu_send(pkt, n) != 0)
		goto fail;
	if (wait_image_version() != 0) {
		log_warn("vpu: firmware version unavailable, continuing\n");
	}

	n = vpu_hfi_build_sys_set_enable(pkt, sizeof(pkt),
					 VPU_HFI_PROP_SYS_CODEC_POWER_PLANE_CTRL,
					 1U);
	if (n == 0 || vpu_send(pkt, n) != 0)
		goto fail;

	/* Consume any final replies now so stale messages don't confuse a later
	 * decode session. HFI SYS_SET_PROPERTY normally has no response. */
	while (vpu_hfi_read(&core.hfi, pkt, sizeof(pkt), &n) > 0)
		;
	vpu_clear_interrupt();
	core.ready = 1;
	set_stage(VPU_STAGE_READY);
	log_info("vpu: Iris firmware online\n");
	free(image);
	return 0;

fail:
	if (image != NULL)
		free(image);
	set_stage(VPU_STAGE_FAILED);
	return -1;
}
