/* SPDX-License-Identifier: GPL-2.0-only */
#include "cam_smmu.h"
#include "cam_hw.h"
#include <ewoksys/dma.h>
#include <string.h>
#include <ewoksys/klog.h>
#include <unistd.h>

#define CAM_SID 0x2060U
#define CAM_SMR_MASK 0x4e0U
#define SMR_VALID (1U << 31)
#define IOVA_BASE 0x10000000ULL
#define IOVA_STRIDE 0x200000ULL /* 2 MiB per slot -> one leaf page each */

#define PAGE_ROOT 0U
#define PAGE_MIDDLE 1U
#define PAGE_LEAF0 2U
#define PAGE_FRAME0 6U
#define PAGE_COUNT 10U

static struct {
    unsigned ready, attempted, touched, published, bank_touched;
    uint32_t cb, smr, cb_base, gr1, bits, old_smr, old_s2cr;
    uint32_t frame_pages;
    struct {
        uint64_t pa, va;
    } pages[PAGE_COUNT];
    struct {
        uint32_t off, wide;
        uint64_t old;
    } saved[16];
    unsigned saved_count;
} smmu;

static uint32_t sm_rd(uint32_t off) {
    return cam_rd(APPS_SMMU_VA, off);
}
static void sm_wr(uint32_t off, uint32_t v) {
    cam_wr(APPS_SMMU_VA, off, v);
}

static uint64_t sm_rd64(uint32_t off) {
    return *(volatile uint64_t*)(uintptr_t)(APPS_SMMU_VA + off);
}
static void sm_wr64(uint32_t off, uint64_t v) {
    *(volatile uint64_t*)(uintptr_t)(APPS_SMMU_VA + off) = v;
    cam_mb();
}

static void smmu_sync(void) {
    sm_wr(smmu.cb_base + 0x610, smmu.cb + 1);
    sm_wr(smmu.cb_base + 0x7f0, 0xffffffffU);
    cam_mb();
    uint64_t deadline = cam_time_ns() + 20000000ULL;
    for (unsigned n = 0; n < 2000; n++) {
        if (!(sm_rd(smmu.cb_base + 0x7f4) & 1U))
            return;
        if (cam_time_ns() >= deadline)
            break;
        usleep(10);
    }
}

static int save_write(uint32_t off, uint64_t value, unsigned wide) {
    if (smmu.saved_count == 16)
        return -1;
    smmu.saved[smmu.saved_count].off = off;
    smmu.saved[smmu.saved_count].wide = wide;
    smmu.saved[smmu.saved_count++].old = wide ? sm_rd64(off) : sm_rd(off);
    smmu.touched = 1;
    if (off >= smmu.cb_base && off < smmu.cb_base + 4096)
        smmu.bank_touched = 1;
    if (wide)
        sm_wr64(off, value);
    else
        sm_wr(off, (uint32_t)value);
    return 0;
}

uint64_t cam_smmu_frame_pa(unsigned slot) {
    return smmu.ready && slot < CAM_SLOTS ? smmu.pages[PAGE_FRAME0 + slot].pa : 0;
}
uint64_t cam_smmu_frame_iova(unsigned slot) {
    return smmu.ready && slot < CAM_SLOTS ? IOVA_BASE + slot * IOVA_STRIDE : 0;
}
void* cam_smmu_frame_va(unsigned slot) {
    return smmu.ready && slot < CAM_SLOTS ? (void*)smmu.pages[PAGE_FRAME0 + slot].va : 0;
}

void cam_smmu_dump_fault(void) {
    if (!smmu.ready)
        return;
    uint32_t base = smmu.cb_base;
    slog("cam_smmu: CB=%u FSR=%x FAR=%llx SYNR=%x,%x GFSR=%x\n", smmu.cb, sm_rd(base + 0x58),
         (unsigned long long)sm_rd64(base + 0x60), sm_rd(base + 0x68), sm_rd(base + 0x6c),
         sm_rd(0x48));
}

/* The real faulting SID may differ from the assumed 0x2060. */
void cam_smmu_scan_faults(void) {
    uint32_t id1 = sm_rd(0x24);
    unsigned shift = id1 >> 31 ? 16 : 12;
    unsigned pages = 1U << (((id1 >> 28) & 7U) + 1);
    unsigned banks = id1 & 255U;

    slog("cam_smmu: scan banks=%u GFSR=%x\n", banks, sm_rd(0x48));
    for (unsigned n = 0; n < banks; n++) {
        uint32_t base = (pages + n) << shift;
        uint32_t fsr = sm_rd(base + 0x58);
        if (fsr)
            slog("cam_smmu: CB%u FSR=%x FAR=%llx SYNR0=%x SYNR1=%x\n", n, fsr,
                 (unsigned long long)sm_rd64(base + 0x60), sm_rd(base + 0x68), sm_rd(base + 0x6c));
    }
}

void cam_smmu_release(void) {
    smmu.ready = 0;
    if (smmu.touched) {
        if (smmu.published)
            sm_wr(0x800 + 4 * smmu.smr, smmu.old_smr);
        if (smmu.bank_touched) {
            sm_wr(smmu.cb_base, 0);
            smmu_sync();
        }
        while (smmu.saved_count) {
            unsigned i = smmu.saved_count - 1;
            if (smmu.saved[i].wide)
                sm_wr64(smmu.saved[i].off, smmu.saved[i].old);
            else
                sm_wr(smmu.saved[i].off, (uint32_t)smmu.saved[i].old);
            smmu.saved_count--;
        }
        if (smmu.published)
            sm_wr(0xc00 + 4 * smmu.smr, smmu.old_s2cr);
        smmu.touched = smmu.published = smmu.bank_touched = 0;
    }
    for (unsigned i = 0; i < PAGE_COUNT; i++) {
        if (smmu.pages[i].va)
            dma_free((ewokos_addr_t)smmu.pages[i].va);
        memset(&smmu.pages[i], 0, sizeof(smmu.pages[i]));
    }
}

int cam_smmu_acquire(uint32_t frame_bytes) {
    static const uint8_t bits[] = {32, 36, 40, 42, 44, 48};

    if (smmu.ready)
        return 0;
    if (smmu.attempted)
        return -1;
    if (frame_bytes == 0)
        return -1;
    smmu.attempted = 1;
    /* Packed RAW10 frame size need not be page-aligned. */
    smmu.frame_pages = (frame_bytes + 4095U) / 4096U;
    if (smmu.frame_pages > 512U)
        return -1; /* one leaf page per slot */
    uint32_t id0 = sm_rd(0x20), id1 = sm_rd(0x24), id2 = sm_rd(0x28);
    uint32_t scr0 = sm_rd(0);
    unsigned shift = id1 >> 31 ? 16 : 12;
    unsigned pages = 1U << (((id1 >> 28) & 7U) + 1);
    unsigned banks = id1 & 255U, routes = id0 & 255U;
    unsigned first_bank = (id1 >> 16) & 255U;

    if (!(id0 & (1U << 30)) || !(id0 & (1U << 27)) || !banks || !routes || !(id2 & (1U << 12)) ||
        (id2 & 15U) > 5 || ((id2 >> 4) & 15U) > 5 || ((id2 >> 8) & 15U) > 5 || (scr0 & 9U) ||
        ((uint64_t)(pages + banks) << shift) > APPS_SMMU_SIZE) {
        slog("cam_smmu: unsupported geometry shift=%u pages=%u banks=%u routes=%u\n", shift, pages,
             banks, routes);
        goto fail;
    }
    smmu.bits = bits[(id2 & 15U) < ((id2 >> 4) & 15U) ? id2 & 15U : (id2 >> 4) & 15U];

    uint8_t reserved[256] = {0};
    smmu.smr = routes;
    for (unsigned i = 0; i < routes; i++) {
        uint32_t smr = sm_rd(0x800 + 4 * i), s2cr = sm_rd(0xc00 + 4 * i);
        if (smr & SMR_VALID) {
            if (((s2cr >> 16) & 3U) == 0)
                reserved[s2cr & 255U] = 1;
            if (!((smr ^ CAM_SID) & ~((smr >> 16) & 0x7fffU) & 0x7fffU)) {
                slog("cam_smmu: SID overlaps firmware SMR=%u value=%x\n", i, smr);
                goto fail;
            }
        } else if (smmu.smr == routes) {
            smmu.smr = i;
        }
    }
    if (smmu.smr == routes) {
        slog("cam_smmu: no unused SMR among %u routes\n", routes);
        goto fail;
    }
    for (smmu.cb = first_bank; smmu.cb < banks; smmu.cb++)
        if (!reserved[smmu.cb] && !(sm_rd((pages + smmu.cb) << shift) & 1U))
            break;
    if (smmu.cb == banks) {
        slog("cam_smmu: no unused CB among %u banks\n", banks);
        goto fail;
    }
    smmu.gr1 = 1U << shift;
    smmu.cb_base = (pages + smmu.cb) << shift;
    smmu.old_smr = sm_rd(0x800 + 4 * smmu.smr);
    smmu.old_s2cr = sm_rd(0xc00 + 4 * smmu.smr);

    for (unsigned i = 0; i < PAGE_COUNT; i++) {
        unsigned size = i >= PAGE_FRAME0 ? smmu.frame_pages * 4096U : 4096U;
        ewokos_addr_t va = dma_alloc(size);
        if (!va)
            goto fail;
        smmu.pages[i].va = va;
        smmu.pages[i].pa = dma_phy_addr(va);
        if (!smmu.pages[i].pa || (smmu.pages[i].pa & 4095U) ||
            smmu.pages[i].pa >= (1ULL << smmu.bits))
            goto fail;
        memset((void*)(uintptr_t)smmu.pages[i].va, 0, size);
    }

    uint64_t* root = (uint64_t*)smmu.pages[PAGE_ROOT].va;
    uint64_t* middle = (uint64_t*)smmu.pages[PAGE_MIDDLE].va;
    root[IOVA_BASE >> 30] = smmu.pages[PAGE_MIDDLE].pa | 3U;
    for (unsigned i = 0; i < CAM_SLOTS; i++) {
        uint64_t* leaf = (uint64_t*)smmu.pages[PAGE_LEAF0 + i].va;
        uint64_t iova = IOVA_BASE + i * IOVA_STRIDE;
        middle[(iova >> 21) & 511U] = smmu.pages[PAGE_LEAF0 + i].pa | 3U;
        for (unsigned j = 0; j < smmu.frame_pages; j++)
            leaf[j] = (smmu.pages[PAGE_FRAME0 + i].pa + 4096U * j) | 0xe43ULL | (3ULL << 53);
    }
    cam_mb();

    uint64_t ttbr = smmu.pages[PAGE_ROOT].pa | ((uint64_t)(smmu.cb + 1) << 48);
    uint32_t base = smmu.cb_base;
    if (save_write(smmu.gr1 + 4 * smmu.cb, 0x1f300, 0) ||
        save_write(smmu.gr1 + 0x800 + 4 * smmu.cb, 1, 0) ||
        save_write(base + 0x10, (7U << 15) | (1U << 4) | (id2 & 15U), 0) ||
        save_write(base + 0x30, (1U << 23) | (2U << 12) | 32U, 0) ||
        save_write(base + 0x20, ttbr, 1) ||
        save_write(base + 0x28, (uint64_t)(smmu.cb + 1) << 48, 1) ||
        save_write(base + 0x38, 0x44, 0) || save_write(base + 0x3c, 0, 0))
        goto fail;
    smmu_sync();
    if (save_write(base, 0x27, 0))
        goto fail;
    smmu.published = 1;
    sm_wr(0xc00 + 4 * smmu.smr, smmu.cb);
    sm_wr(0x800 + 4 * smmu.smr, SMR_VALID | CAM_SID | (CAM_SMR_MASK << 16));
    /* Clear stale faults so later reads show only fresh VFE faults. */
    sm_wr(smmu.cb_base + 0x58, 0xffffffffU);
    sm_wr(0x48, 0xffffffffU);
    cam_mb();

    slog("cam_smmu: VFE3 SID=%x mask=%x CB=%u SMR=%u IOVA=%llx slots=%u pages/slot=%u\n", CAM_SID,
         CAM_SMR_MASK, smmu.cb, smmu.smr, (unsigned long long)IOVA_BASE, CAM_SLOTS,
         smmu.frame_pages);
    smmu.ready = 1;
    return 0;
fail:
    slog("cam_smmu: setup failed\n");
    cam_smmu_release();
    return -1;
}