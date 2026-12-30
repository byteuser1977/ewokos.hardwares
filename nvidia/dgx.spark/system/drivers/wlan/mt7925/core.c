/* MT7925 PCI probe, hardware reset and MAC initialization. */
#include "mt7925.h"
#include <string.h>

#include <ewoksys/syscall.h>
#include <dgx_spark.h>

static ewokos_addr_t pci_pctl(u32 op, dgx_pci_cfg_t *c)
{
    return syscall3(SYS_PLATFORM_CTL, op, (ewokos_addr_t)c, sizeof(*c));
}

static u32 pci_r32_seg(u32 seg, u8 bus, u8 dev, u8 fn, u16 off)
{
    dgx_pci_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.seg = seg;
    c.bus = bus;
    c.dev = dev;
    c.fn = fn;
    c.width = 4;
    c.off = off;
    if (pci_pctl(DGX_PLATFORM_PCI_CFG_READ, &c) != 0)
        return 0xffffffffu;
    return c.val;
}

static u16 pci_r16_seg(u32 seg, u8 bus, u8 dev, u8 fn, u16 off)
{
    dgx_pci_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.seg = seg;
    c.bus = bus;
    c.dev = dev;
    c.fn = fn;
    c.width = 2;
    c.off = off;
    if (pci_pctl(DGX_PLATFORM_PCI_CFG_READ, &c) != 0)
        return 0xffffu;
    return (u16)c.val;
}

static void pci_w16_seg(u32 seg, u8 bus, u8 dev, u8 fn, u16 off, u16 val)
{
    dgx_pci_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.seg = seg;
    c.bus = bus;
    c.dev = dev;
    c.fn = fn;
    c.width = 2;
    c.off = off;
    c.val = val;
    (void)pci_pctl(DGX_PLATFORM_PCI_CFG_WRITE, &c);
}

static int mt_is_7925(u32 id)
{
    if ((id & 0xffffu) != MT_VENDOR)
        return 0;
    u32 dev = id >> 16;
    return dev == MT_DEVICE_7925 || dev == MT_DEVICE_7925_PCI;
}

static int mt_pci_probe(struct mt_dev *d)
{
    u32 seg;
    int bus, dev, fn;

    d->mmio = NULL;
    for (seg = 0; seg < 16 && !d->mmio; seg++) {
        for (bus = 0; bus < 2 && !d->mmio; bus++) {
            for (dev = 0; dev < 32 && !d->mmio; dev++) {
                for (fn = 0; fn < 8 && !d->mmio; fn++) {
                    u32 id = pci_r32_seg(seg, (u8)bus, (u8)dev, (u8)fn, 0);
                    u32 low, hi;
                    u64 bar;
                    u16 cmd;
                    ewokos_addr_t va;

                    if (id == 0xffffffffu) {
                        if (fn == 0)
                            break;
                        continue;
                    }
                    if (!mt_is_7925(id))
                        continue;
                    low = pci_r32_seg(seg, (u8)bus, (u8)dev, (u8)fn, 0x10);
                    if (low == 0xffffffffu || (low & 1u) || (low & 6u) != 4u)
                        continue;
                    hi = pci_r32_seg(seg, (u8)bus, (u8)dev, (u8)fn, 0x14);
                    bar = (low & ~0xfu) | ((u64)hi << 32);
                    cmd = pci_r16_seg(seg, (u8)bus, (u8)dev, (u8)fn, 0x04);
                    cmd |= 0x0002 | 0x0004 | 0x0400;   /* MEM | MASTER | INTX_DIS */
                    pci_w16_seg(seg, (u8)bus, (u8)dev, (u8)fn, 0x04, cmd);
                    va = syscall3(SYS_MEM_MAP_NOCACHE,
                                  (ewokos_addr_t)MT_BAR_VA,
                                  (ewokos_addr_t)bar, MT_BAR_SIZE);
                    if (va != (ewokos_addr_t)MT_BAR_VA) {
                        brcm_log("mt: BAR0 map failed bar=%llx va=%llx\n",
                                 (unsigned long long)bar,
                                 (unsigned long long)va);
                        continue;
                    }
                    brcm_log("mt: found 14c3:%04x at %x:%02x:%02x.%u bar=%llx\n",
                             (unsigned)(id >> 16), (unsigned)seg, bus, dev, fn,
                             (unsigned long long)bar);
                    d->bus = (u8)bus;
                    d->slot = (u8)dev;
                    d->fn = (u8)fn;
                    d->bar = bar;
                    d->mmio = (volatile u8 *)(uintptr_t)va;
                }
            }
        }
    }
    if (!d->mmio)
        return -1;
    return 0;
}

int mt_wfsys_reset(struct mt_dev *d)
{
    mt_rmw(d, MT_WFSYS_SW_RST, BIT(0), 0);
    usleep(50000);
    mt_rmw(d, MT_WFSYS_SW_RST, BIT(0), BIT(0));
    if (!mt_poll(d, MT_WFSYS_SW_RST, BIT(4), BIT(4), 500)) {
        brcm_log("mt: wfsys reset timeout rst=%08x\n",
                 (unsigned)mt_rr(d, MT_WFSYS_SW_RST));
        return -1;
    }
    return 0;
}

int mt_core_probe(struct mt_dev *d)
{
    u32 chip, rev;
    int ret;

    ret = mt_pci_probe(d);
    if (ret) {
        brcm_log("mt: no MT7925 device found\n");
        return ret;
    }

    brcm_log("mt: pre own lpctl=%08x misc=%08x wfsys=%08x\n",
             (unsigned)mt_rr(d, MT_CONN_ON_LPCTL),
             (unsigned)mt_rr(d, MT_CONN_ON_MISC),
             (unsigned)mt_rr(d, MT_WFSYS_SW_RST));
    ret = mt_fw_own(d);
    brcm_log("mt: fw_own=%d lpctl=%08x\n", ret,
             (unsigned)mt_rr(d, MT_CONN_ON_LPCTL));
    if (ret)
        return ret;
    ret = mt_drv_own(d);
    brcm_log("mt: drv_own=%d lpctl=%08x\n", ret,
             (unsigned)mt_rr(d, MT_CONN_ON_LPCTL));
    if (ret) {
        brcm_log("mt: recovering stuck ownership via wfsys reset\n");
        mt_wfsys_reset(d);
        usleep(50000);
        brcm_log("mt: post reset lpctl=%08x misc=%08x wfsys=%08x\n",
                 (unsigned)mt_rr(d, MT_CONN_ON_LPCTL),
                 (unsigned)mt_rr(d, MT_CONN_ON_MISC),
                 (unsigned)mt_rr(d, MT_WFSYS_SW_RST));
        ret = mt_fw_own(d);
        brcm_log("mt: retry fw_own=%d lpctl=%08x\n", ret,
                 (unsigned)mt_rr(d, MT_CONN_ON_LPCTL));
        if (ret)
            return ret;
        ret = mt_drv_own(d);
        brcm_log("mt: retry drv_own=%d lpctl=%08x\n", ret,
                 (unsigned)mt_rr(d, MT_CONN_ON_LPCTL));
        if (ret)
            return ret;
    }

    chip = mt_rr(d, MT_HW_CHIPID);
    rev = mt_rr(d, MT_HW_REV);
    d->chip_id = chip;
    d->hw_rev = rev;
    brcm_log("mt: %02x:%02x.%u chipid=%08x rev=%08x\n",
             d->bus, d->slot, d->fn, (unsigned)chip, (unsigned)rev);

    mt_rmw(d, MT_HW_EMI_CTL, BIT(1), BIT(1));
    ret = mt_wfsys_reset(d);
    if (ret)
        return ret;

    mt_wr(d, MT_WFDMA0_HOST_INT_ENA, 0);
    mt_wr(d, MT_PCIE_MAC_INT_ENABLE, 0xff);

    ret = mt_dma_alloc_rings(d);
    if (ret) {
        brcm_log("mt: dma ring setup failed\n");
        return ret;
    }
    d->bss_idx = 0;
    d->omac_idx = 0;
    d->band_idx = 0xff;
    d->wmm_idx = 0;
    d->bss_wcid = 19;
    d->sta_wcid = 1;
    return 0;
}

void mt_mac_wtbl_update(struct mt_dev *d, u16 idx, u32 mask)
{
    mt_rmw(d, MT7925_WTBL_UPDATE, MT_WTBL_UPDATE_WLAN_IDX,
           MT_FP(MT_WTBL_UPDATE_WLAN_IDX, idx) | mask);
    mt_poll(d, MT7925_WTBL_UPDATE, MT_WTBL_UPDATE_BUSY, 0, 500);
}

void mt_mac_set_fixed_rate_table(struct mt_dev *d, u8 tbl_idx, u16 rate_idx)
{
    u32 ctrl = MT_WTBL_ITCR_WR | MT_WTBL_ITCR_EXEC | tbl_idx;

    mt_wr(d, MT_WTBL_ITDR0, rate_idx);
    mt_wr(d, MT_WTBL_ITDR1, MT_WTBL_SPE_IDX_SEL);
    mt_wr(d, MT_WTBL_ITCR, ctrl);
}

static void mac_init_band(struct mt_dev *d, u8 band)
{
    /* TMAC_CTCR0 */
    mt_rmw(d, MT_TMAC_CTCR0(band), GENMASK(5, 0), 0x3f);
    mt_rmw(d, MT_TMAC_CTCR0(band), BIT(17) | BIT(18), BIT(17) | BIT(18));
    /* RMAC MIB timers */
    mt_rmw(d, MT_WF_RMAC_MIB_TIME0(band), BIT(30), BIT(30));
    mt_rmw(d, MT_WF_RMAC_MIB_AIRTIME0(band), BIT(30), BIT(30));
    /* MIB tx/rx duration reporting */
    mt_rmw(d, MT_MIB_SCR1(band), BIT(8) | BIT(9), BIT(8) | BIT(9));
    /* DMA max rx len = 1536, disable rx rate report */
    mt_rmw(d, MT_DMA_DCR0(band), GENMASK(15, 3), 1536u << 3);
    mt_rmw(d, MT_DMA_DCR0(band), BIT(23), 0);
    /* WTBLOFF RSCR: RCPI mode 0, param 3 */
    mt_rmw(d, MT_WTBLOFF_TOP_RSCR(band), (3u << 30) | (3u << 24),
           (0u << 30) | (3u << 24));
}

static const u16 basic_rate_tbl[12] = {
    0, 1, 2, 3,
    (1 << 6) | 11, (1 << 6) | 15, (1 << 6) | 10, (1 << 6) | 14,
    (1 << 6) | 9,  (1 << 6) | 13, (1 << 6) | 8,  (1 << 6) | 12,
};

int mt_mac_init(struct mt_dev *d)
{
    int i;

    mt_rmw(d, MT_MDP_DCR1, GENMASK(15, 3), 1536u << 3);
    mt_rmw(d, MT_MDP_DCR0, BIT(15), BIT(15));

    for (i = 0; i < 20; i++)
        mt_mac_wtbl_update(d, (u16)i, MT_WTBL_UPDATE_ADM_COUNT_CLEAR);
    for (i = 0; i < 2; i++)
        mac_init_band(d, (u8)i);
    for (i = 0; i < 12; i++)
        mt_mac_set_fixed_rate_table(d, (u8)(14 + i), basic_rate_tbl[i]);
    return 0;
}
