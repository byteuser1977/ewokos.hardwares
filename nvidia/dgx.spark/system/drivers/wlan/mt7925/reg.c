/* Register access with MT7925 fixed address map and L1 remap window. */
#include "mt7925.h"

struct mt_reg_map {
    u32 phys;
    u32 maps;
    u32 size;
};

/* mt7925 default_fixed_map (Linux drivers/net/wireless/mediatek/mt76/mt7925/pci.c) */
static const struct mt_reg_map fixed_map[] = {
    { 0x830c0000, 0x000000, 0x0001000 }, /* WF_MCU_BUS_CR_REMAP */
    { 0x54000000, 0x002000, 0x0001000 }, /* WFDMA PCIE0 MCU DMA0 */
    { 0x55000000, 0x003000, 0x0001000 }, /* WFDMA PCIE0 MCU DMA1 */
    { 0x56000000, 0x004000, 0x0001000 }, /* WFDMA reserved */
    { 0x57000000, 0x005000, 0x0001000 }, /* WFDMA MCU wrap CR */
    { 0x58000000, 0x006000, 0x0001000 }, /* WFDMA PCIE1 MCU DMA0 */
    { 0x59000000, 0x007000, 0x0001000 }, /* WFDMA PCIE1 MCU DMA1 */
    { 0x820c0000, 0x008000, 0x0004000 }, /* WF_UMAC_TOP (PLE) */
    { 0x820c8000, 0x00c000, 0x0002000 }, /* WF_UMAC_TOP (PSE) */
    { 0x820cc000, 0x00e000, 0x0002000 }, /* WF_UMAC_TOP (PP) */
    { 0x74030000, 0x010000, 0x0001000 }, /* PCIe MAC */
    { 0x820e0000, 0x020000, 0x0000400 }, /* WF_LMAC_TOP BN0 (WF_CFG) */
    { 0x820e1000, 0x020400, 0x0000200 }, /* WF_LMAC_TOP BN0 (WF_TRB) */
    { 0x820e2000, 0x020800, 0x0000400 }, /* WF_LMAC_TOP BN0 (WF_AGG) */
    { 0x820e3000, 0x020c00, 0x0000400 }, /* WF_LMAC_TOP BN0 (WF_ARB) */
    { 0x820e4000, 0x021000, 0x0000400 }, /* WF_LMAC_TOP BN0 (WF_TMAC) */
    { 0x820e5000, 0x021400, 0x0000800 }, /* WF_LMAC_TOP BN0 (WF_RMAC) */
    { 0x820ce000, 0x021c00, 0x0000200 }, /* WF_LMAC_TOP (WF_SEC) */
    { 0x820e7000, 0x021e00, 0x0000200 }, /* WF_LMAC_TOP BN0 (WF_DMA) */
    { 0x820cf000, 0x022000, 0x0001000 }, /* WF_LMAC_TOP (WF_PF) */
    { 0x820e9000, 0x023400, 0x0000200 }, /* WF_LMAC_TOP BN0 (WF_WTBLOFF) */
    { 0x820ea000, 0x024000, 0x0000200 }, /* WF_LMAC_TOP BN0 (WF_ETBF) */
    { 0x820eb000, 0x024200, 0x0000400 }, /* WF_LMAC_TOP BN0 (WF_LPON) */
    { 0x820ec000, 0x024600, 0x0000200 }, /* WF_LMAC_TOP BN0 (WF_INT) */
    { 0x820ed000, 0x024800, 0x0000800 }, /* WF_LMAC_TOP BN0 (WF_MIB) */
    { 0x820ca000, 0x026000, 0x0002000 }, /* WF_LMAC_TOP BN0 (WF_MUCOP) */
    { 0x820d0000, 0x030000, 0x0010000 }, /* WF_LMAC_TOP (WF_WTBLON) */
    { 0x40000000, 0x070000, 0x0010000 }, /* WF_UMAC_SYSRAM */
    { 0x00400000, 0x080000, 0x0010000 }, /* WF_MCU_SYSRAM */
    { 0x00410000, 0x090000, 0x0010000 }, /* WF_MCU_SYSRAM (configure) */
    { 0x820f0000, 0x0a0000, 0x0000400 }, /* WF_LMAC_TOP BN1 (WF_CFG) */
    { 0x820f1000, 0x0a0600, 0x0000200 }, /* WF_LMAC_TOP BN1 (WF_TRB) */
    { 0x820f2000, 0x0a0800, 0x0000400 }, /* WF_LMAC_TOP BN1 (WF_AGG) */
    { 0x820f3000, 0x0a0c00, 0x0000400 }, /* WF_LMAC_TOP BN1 (WF_ARB) */
    { 0x820f4000, 0x0a1000, 0x0000400 }, /* WF_LMAC_TOP BN1 (WF_TMAC) */
    { 0x820f5000, 0x0a1400, 0x0000800 }, /* WF_LMAC_TOP BN1 (WF_RMAC) */
    { 0x820f7000, 0x0a1e00, 0x0000200 }, /* WF_LMAC_TOP BN1 (WF_DMA) */
    { 0x820f9000, 0x0a3400, 0x0000200 }, /* WF_LMAC_TOP BN1 (WF_WTBLOFF) */
    { 0x820fa000, 0x0a4000, 0x0000200 }, /* WF_LMAC_TOP BN1 (WF_ETBF) */
    { 0x820fb000, 0x0a4200, 0x0000400 }, /* WF_LMAC_TOP BN1 (WF_LPON) */
    { 0x820fc000, 0x0a4600, 0x0000200 }, /* WF_LMAC_TOP BN1 (WF_INT) */
    { 0x820fd000, 0x0a4800, 0x0000800 }, /* WF_LMAC_TOP BN1 (WF_MIB) */
    { 0x820c4000, 0x0a8000, 0x0004000 }, /* WF_LMAC_TOP BN1 (WF_MUCOP) */
    { 0x820b0000, 0x0ae000, 0x0001000 }, /* [APB2] WFSYS_ON */
    { 0x80020000, 0x0b0000, 0x0010000 }, /* WF_TOP_MISC_OFF */
    { 0x81020000, 0x0c0000, 0x0010000 }, /* WF_TOP_MISC_ON */
    { 0x7c020000, 0x0d0000, 0x0010000 }, /* CONN_INFRA, wfdma */
    { 0x7c060000, 0x0e0000, 0x0010000 }, /* CONN_INFRA, conn_host_csr_top */
    { 0x7c000000, 0x0f0000, 0x0010000 }, /* CONN_INFRA */
    { 0x70020000, 0x1f0000, 0x0010000 }, /* Reserved for CBTOP */
    { 0x7c500000, 0x060000, 0x200000 },  /* remap */
};

#define MT_HIF_REMAP_L1        0x155024u
#define MT_HIF_REMAP_BASE_L1   0x130000u
#define MT_HIF_REMAP_L2        0x0120u
#define MT_HIF_REMAP_BASE_L2   0x18500000u

static inline u32 mmio_rd(struct mt_dev *d, u32 ofs)
{
    return *(volatile u32 *)(d->mmio + ofs);
}

static inline void mmio_wr(struct mt_dev *d, u32 ofs, u32 val)
{
    *(volatile u32 *)(d->mmio + ofs) = val;
}

/* Returns BAR offset, or 0xffffffff when the address needs L1/L2 remap. */
static u32 mt_fixed_map(u32 addr)
{
    unsigned i;

    for (i = 0; i < sizeof(fixed_map) / sizeof(fixed_map[0]); i++) {
        u32 ofs;
        if (addr < fixed_map[i].phys)
            continue;
        ofs = addr - fixed_map[i].phys;
        if (ofs > fixed_map[i].size)
            continue;
        return fixed_map[i].maps + ofs;
    }
    return 0xffffffffu;
}

static bool mt_is_l1(u32 addr)
{
    return (addr >= 0x18000000u && addr < 0x18c00000u) ||
           (addr >= 0x70000000u && addr < 0x78000000u) ||
           (addr >= 0x7c000000u && addr < 0x7c400000u);
}

static u32 l1_rd(struct mt_dev *d, u32 addr)
{
    u32 backup = mmio_rd(d, MT_HIF_REMAP_L1);
    u32 base = (addr >> 16) & 0xffffu;
    u32 val;

    mmio_wr(d, MT_HIF_REMAP_L1, (backup & 0xffffu) | (base << 16));
    val = mmio_rd(d, MT_HIF_REMAP_BASE_L1 + (addr & 0xffffu));
    mmio_wr(d, MT_HIF_REMAP_L1, backup);
    return val;
}

static void l1_wr(struct mt_dev *d, u32 addr, u32 val)
{
    u32 backup = mmio_rd(d, MT_HIF_REMAP_L1);
    u32 base = (addr >> 16) & 0xffffu;

    mmio_wr(d, MT_HIF_REMAP_L1, (backup & 0xffffu) | (base << 16));
    mmio_wr(d, MT_HIF_REMAP_BASE_L1 + (addr & 0xffffu), val);
    mmio_wr(d, MT_HIF_REMAP_L1, backup);
}

u32 mt_rr(struct mt_dev *d, u32 addr)
{
    u32 ofs;

    if (addr < 0x200000u)
        return mmio_rd(d, addr);
    ofs = mt_fixed_map(addr);
    if (ofs != 0xffffffffu)
        return mmio_rd(d, ofs);
    if (mt_is_l1(addr))
        return l1_rd(d, addr);
    /* L2 window is unused by this driver */
    return 0xffffffffu;
}

void mt_wr(struct mt_dev *d, u32 addr, u32 val)
{
    u32 ofs;

    if (addr < 0x200000u) {
        mmio_wr(d, addr, val);
        return;
    }
    ofs = mt_fixed_map(addr);
    if (ofs != 0xffffffffu) {
        mmio_wr(d, ofs, val);
        return;
    }
    if (mt_is_l1(addr)) {
        l1_wr(d, addr, val);
        return;
    }
}

u32 mt_rmw(struct mt_dev *d, u32 addr, u32 mask, u32 val)
{
    u32 cur = mt_rr(d, addr);
    /* Linux mt76_rmw semantics: bits inside mask come from val, bits
     * outside mask are preserved from the current register value. */
    u32 next = val | (cur & ~mask);
    mt_wr(d, addr, next);
    return next;
}

int mt_poll(struct mt_dev *d, u32 addr, u32 mask, u32 expected, int ms)
{
    int i;
    for (i = 0; i < ms * 10; i++) {
        if ((mt_rr(d, addr) & mask) == expected)
            return 1;
        usleep(100);
    }
    return 0;
}
