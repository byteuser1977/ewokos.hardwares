/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The VPU is the only SC8280XP client whose upstream DTS entry is a single
 * 0x2a00 stream id. This is the same app_smmu programming the gaokun-camera
 * driver validated (3-level, 4 KiB granule, short-descriptor-style leaf attrs).
 */
#include "vpu_smmu.h"
#include "vpu_hw.h"

#include <string.h>
#include "vpu_os.h"

#define VPU_SID            0x2a00U
#define VPU_SMR_MASK       0x400U
#define SMR_VALID          (1U << 31)

#define VPU_IOVA_BASE      0x30000000ULL
#define VPU_IOVA_WINDOW    (256U * 1024U * 1024U)
#define VPU_LEAF_COUNT     (VPU_IOVA_WINDOW >> 21)

#define LEAF_ATTR          0xe43ULL
#define LEAF_MEMATTR       (3ULL << 53)

struct vpu_smmu_leaf {
	uint64_t ref;
	uint64_t pa;
	void *va;
	unsigned present;
};

static struct {
	unsigned ready, touched;
	uint32_t cb, smr, cb_base, gr1, bits;
	uint32_t old_smr, old_s2cr;
	uint64_t root_ref, root_pa;
	void *root_va;
	uint64_t middle_ref, middle_pa;
	void *middle_va;
	struct vpu_smmu_leaf leaf[VPU_LEAF_COUNT];
} smmu;

static uint32_t sm_rd(uint32_t off)
{
	return vpu_reg_rd(APPS_SMMU_VA, off);
}

static void sm_wr(uint32_t off, uint32_t v)
{
	vpu_reg_wr(APPS_SMMU_VA, off, v);
}

static uint64_t sm_rd64(uint32_t off)
{
	return vpu_reg_rd64(APPS_SMMU_VA, off);
}

static void sm_wr64(uint32_t off, uint64_t v)
{
	vpu_reg_wr64(APPS_SMMU_VA, off, v);
}

/* Context-bank sync after TTBR/SCTLR changes; same sequence as the VFE. */
static void smmu_sync(void)
{
	uint64_t deadline;
	unsigned n;

	sm_wr(smmu.cb_base + 0x610, smmu.cb + 1);
	sm_wr(smmu.cb_base + 0x7f0, 0xffffffffU);
	vpu_mb();
	deadline = vpu_now_ns() + 20000000ULL;
	for (n = 0; n < 2000; n++) {
		if (!(sm_rd(smmu.cb_base + 0x7f4) & 1U))
			return;
		if (vpu_now_ns() >= deadline)
			break;
		OSSelfNanoSleep(10000ULL);
	}
}

static int alloc_page(uint64_t *ref, uint64_t *pa, void **va)
{
	uint64_t r;

	r = vpu_dma_alloc(4096);
	if (r == 0)
		return -1;
	*va = vpu_dma_va(r);
	*pa = vpu_dma_pa(r);
	if (*va == NULL || *pa == 0 || (*pa & 4095U) ||
	    *pa >= (1ULL << smmu.bits)) {
		vpu_dma_free(r);
		*va = NULL;
		*pa = 0;
		return -1;
	}
	memset(*va, 0, 4096);
	*ref = r;
	return 0;
}

void vpu_smmu_dump_fault(void)
{
	uint32_t base;

	if (!smmu.ready)
		return;
	base = smmu.cb_base;
	log_error("vpu_smmu: CB=%u FSR=%x FAR=%llx SYNR=%x,%x GFSR=%x\n",
		  smmu.cb, sm_rd(base + 0x58),
		  (unsigned long long)sm_rd64(base + 0x60),
		  sm_rd(base + 0x68), sm_rd(base + 0x6c), sm_rd(0x48));
}

int vpu_smmu_init(void)
{
	static const uint8_t bits[] = { 32, 36, 40, 42, 44, 48 };
	uint8_t reserved[256];
	uint32_t id0, id1, id2, scr0;
	unsigned shift, pages, banks, routes, first_bank;
	uint64_t ttbr;
	uint32_t base;
	unsigned i;

	if (smmu.ready)
		return 0;

	id0 = sm_rd(0x20);
	id1 = sm_rd(0x24);
	id2 = sm_rd(0x28);
	scr0 = sm_rd(0);
	shift = id1 >> 31 ? 16 : 12;
	pages = 1U << (((id1 >> 28) & 7U) + 1);
	banks = id1 & 255U;
	routes = id0 & 255U;
	first_bank = (id1 >> 16) & 255U;
	if (!(id0 & (1U << 30)) || !(id0 & (1U << 27)) || !banks || !routes ||
	    !(id2 & (1U << 12)) || (id2 & 15U) > 5 || ((id2 >> 4) & 15U) > 5 ||
	    ((id2 >> 8) & 15U) > 5 || (scr0 & 9U) ||
	    ((uint64_t)(pages + banks) << shift) > APPS_SMMU_SIZE) {
		log_error("vpu_smmu: unsupported geometry shift=%u pages=%u banks=%u routes=%u\n",
			  shift, pages, banks, routes);
		goto fail;
	}
	smmu.bits = bits[(id2 & 15U) < ((id2 >> 4) & 15U) ?
			 id2 & 15U : (id2 >> 4) & 15U];
	memset(reserved, 0, sizeof(reserved));
	smmu.smr = routes;
	for (i = 0; i < routes; i++) {
		uint32_t smr = sm_rd(0x800 + 4 * i);
		uint32_t s2cr = sm_rd(0xc00 + 4 * i);

		if (smr & SMR_VALID) {
			if (((s2cr >> 16) & 3U) == 0)
				reserved[s2cr & 255U] = 1;
			if (!((smr ^ VPU_SID) &
			      ~((smr >> 16) & 0x7fffU) & 0x7fffU)) {
				log_error("vpu_smmu: SID overlaps SMR=%u value=%x\n",
					  i, smr);
				goto fail;
			}
		} else if (smmu.smr == routes) {
			smmu.smr = i;
		}
	}
	if (smmu.smr == routes) {
		log_error("vpu_smmu: no unused SMR among %u routes\n", routes);
		goto fail;
	}
	for (smmu.cb = first_bank; smmu.cb < banks; smmu.cb++)
		if (!reserved[smmu.cb] &&
		    !(sm_rd((pages + smmu.cb) << shift) & 1U))
			break;
	if (smmu.cb == banks) {
		log_error("vpu_smmu: no unused CB among %u banks\n", banks);
		goto fail;
	}
	smmu.gr1 = 1U << shift;
	smmu.cb_base = (pages + smmu.cb) << shift;
	smmu.old_smr = sm_rd(0x800 + 4 * smmu.smr);
	smmu.old_s2cr = sm_rd(0xc00 + 4 * smmu.smr);

	if (alloc_page(&smmu.root_ref, &smmu.root_pa, &smmu.root_va) != 0 ||
	    alloc_page(&smmu.middle_ref, &smmu.middle_pa, &smmu.middle_va) != 0)
		goto fail;
	((uint64_t *)smmu.root_va)[VPU_IOVA_BASE >> 30] =
		smmu.middle_pa | 3U;
	vpu_mb();

	ttbr = smmu.root_pa | ((uint64_t)(smmu.cb + 1) << 48);
	base = smmu.cb_base;
	sm_wr(smmu.gr1 + 4 * smmu.cb, 0x1f300);
	sm_wr(smmu.gr1 + 0x800 + 4 * smmu.cb, 1);
	sm_wr(base + 0x10, (7U << 15) | (1U << 4) | (id2 & 15U));
	sm_wr(base + 0x30, (1U << 23) | (2U << 12) | 32U);
	sm_wr64(base + 0x20, ttbr);
	sm_wr64(base + 0x28, (uint64_t)(smmu.cb + 1) << 48);
	sm_wr(base + 0x38, 0x44);
	sm_wr(base + 0x3c, 0);
	smmu_sync();
	sm_wr(base, 0x27);

	sm_wr(0xc00 + 4 * smmu.smr, smmu.cb);
	sm_wr(0x800 + 4 * smmu.smr,
	      SMR_VALID | VPU_SID | (VPU_SMR_MASK << 16));
	sm_wr(smmu.cb_base + 0x58, 0xffffffffU);
	sm_wr(0x48, 0xffffffffU);
	vpu_mb();

	log_info("vpu_smmu: SID=%x mask=%x CB=%u SMR=%u IOVA=%llx\n",
		 VPU_SID, VPU_SMR_MASK, smmu.cb, smmu.smr,
		 (unsigned long long)VPU_IOVA_BASE);
	smmu.ready = 1;
	return 0;
fail:
	smmu.ready = 0;
	return -1;
}

int vpu_smmu_map(uint32_t iova, uint64_t pa, uint32_t size)
{
	uint64_t end = (uint64_t)iova + size;
	uint32_t off;

	if (!smmu.ready)
		return -1;
	if ((iova & 4095U) || (pa & 4095U) || (size & 4095U) || size == 0 ||
	    iova < VPU_IOVA_BASE || end < iova ||
	    end > VPU_IOVA_BASE + VPU_IOVA_WINDOW)
		return -1;
	if ((uint64_t)pa + size > (1ULL << smmu.bits))
		return -1;

	for (off = 0; off < size; off += 4096U) {
		uint64_t page_iova = (uint64_t)iova + off;
		unsigned leaf_index = (unsigned)((page_iova - VPU_IOVA_BASE) >> 21);
		unsigned ent = (unsigned)((page_iova >> 12) & 511U);
		struct vpu_smmu_leaf *lf;

		if (leaf_index >= VPU_LEAF_COUNT)
			goto fail;
		lf = &smmu.leaf[leaf_index];
		if (!lf->present) {
			if (alloc_page(&lf->ref, &lf->pa, &lf->va) != 0)
				goto fail;
			((uint64_t *)smmu.middle_va)[(page_iova >> 21) & 511U] =
				lf->pa | 3U;
			lf->present = 1;
			smmu.touched = 1;
		}
		((uint64_t *)lf->va)[ent] =
			(pa + off) | LEAF_ATTR | LEAF_MEMATTR;
	}
	vpu_mb();
	smmu_sync();
	return 0;
fail:
	return -1;
}
