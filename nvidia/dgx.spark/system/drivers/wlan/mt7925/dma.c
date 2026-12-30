/* MT7925 WFDMA rings (polled) and DMA buffer management. */
#include "mt7925.h"

static void mt_zero(void *dst, u32 bytes)
{
    u8 *p = (u8 *)dst;
#if defined(__x86_64__)
    u32 n = bytes >> 4;
    if (n) {
        u64 i = n;
        __asm__ __volatile__(
            "xor %%eax, %%eax\n\t"
            "1:\n\t"
            "movdqu %%xmm0, (%0)\n\t"
            "add $16, %0\n\t"
            "dec %1\n\t"
            "jnz 1b\n\t"
            : "+r"(p), "+r"(i)
            :
            : "xmm0", "eax", "memory");
        bytes &= 15u;
    }
#endif
    while (bytes--)
        *p++ = 0;
}

static u8 *mt_dma_alloc_region(struct mt_dev *d, u32 size, ewokos_addr_t *pa)
{
    ewokos_addr_t va = dma_alloc(size);
    ewokos_addr_t p;
    (void)d;
    if (!va) {
        brcm_log("mt: dma_alloc(%u) failed\n", (unsigned)size);
        return NULL;
    }
    p = dma_phy_addr(va);
    if (p >> 32)
        brcm_log("mt: warning DMA pa above 4G: %llx size=%u\n",
                 (unsigned long long)p, (unsigned)size);
    mt_zero((void *)(uintptr_t)va, size);
    *pa = p;
    return (u8 *)(uintptr_t)va;
}

static void ring_reset(struct mt_dev *d, struct mt_ring *r, u32 ndesc,
                       u32 ring_addr, u32 buf_size)
{
    u32 i;
    ewokos_addr_t pa;

    r->ndesc = ndesc;
    r->ring_addr = ring_addr;
    r->buf_size = buf_size;
    r->head = r->tail = r->queued = 0;

    r->desc = (volatile struct mt_desc *)mt_dma_alloc_region(d,
                        ndesc * sizeof(struct mt_desc), &pa);
    r->desc_pa = pa;
    if (!r->desc)
        return;

    for (i = 0; i < ndesc; i++) {
        r->desc[i].buf0 = 0;
        r->desc[i].ctrl = MT_DMA_CTL_DMA_DONE;
        r->desc[i].buf1 = 0;
        r->desc[i].info = 0;
    }
    __sync_synchronize();
    mt_wr(d, ring_addr + 0x08, 0);          /* cpu_idx */
    mt_wr(d, ring_addr + 0x0c, 0);          /* dma_idx */
    mt_wr(d, ring_addr + 0x04, ndesc);      /* ring_size */
    mt_wr(d, ring_addr + 0x00, (u32)r->desc_pa); /* desc_base */
    __sync_synchronize();
}

static void rx_ring_fill(struct mt_dev *d, struct mt_ring *r)
{
    u32 i;
    ewokos_addr_t pa;

    if (!r->desc || r->bufs)
        return;
    r->bufs = mt_dma_alloc_region(d, r->ndesc * r->buf_size, &pa);
    r->bufs_pa = pa;
    if (!r->bufs) {
        brcm_log("mt: rx ring %08x buffer alloc failed\n", (unsigned)r->ring_addr);
        return;
    }
    /* fill all but one descriptor, like mt76_dma_rx_fill_buf() */
    for (i = 0; i < r->ndesc - 1; i++) {
        volatile struct mt_desc *desc = &r->desc[i];
        desc->buf0 = (u32)(r->bufs_pa + (ewokos_addr_t)i * r->buf_size);
        desc->buf1 = 0;
        desc->info = 0;
        desc->ctrl = MT_FP(MT_DMA_CTL_SD_LEN0, r->buf_size);
        r->head = (i + 1) % r->ndesc;
        r->queued++;
    }
    __sync_synchronize();
    mt_wr(d, r->ring_addr + 0x08, r->head); /* kick */
}

static void dma_disable(struct mt_dev *d)
{
    u32 cfg = mt_rr(d, MT_WFDMA0_GLO_CFG);

    cfg &= ~(MT_WFDMA_CFG_TX_DMA_EN | MT_WFDMA_CFG_RX_DMA_EN |
             MT_WFDMA_CFG_DISP_CHAIN | MT_WFDMA_CFG_OMIT_TX_INFO |
             MT_WFDMA_CFG_OMIT_RX_INFO | MT_WFDMA_CFG_OMIT_RX_PFET2);
    mt_wr(d, MT_WFDMA0_GLO_CFG, cfg);
    mt_poll(d, MT_WFDMA0_GLO_CFG,
            MT_WFDMA_CFG_TX_DMA_BUSY | MT_WFDMA_CFG_RX_DMA_BUSY, 0, 100);

    /* disable dmashel and bypass it */
    mt_rmw(d, MT_WFDMA0_GLO_CFG_EXT0, BIT(6), 0);
    mt_wr(d, MT_DMASHDL_SW_CONTROL, mt_rr(d, MT_DMASHDL_SW_CONTROL) | BIT(28));

    mt_rmw(d, MT_WFDMA0_RST, BIT(4) | BIT(5), 0);
    mt_rmw(d, MT_WFDMA0_RST, BIT(4) | BIT(5), BIT(4) | BIT(5));
}

static void wfdma_prefetch(struct mt_dev *d)
{
#define PREFETCH(base, depth) (((u32)(base) << 16) | (u32)(depth))
    mt_wr(d, MT_WFDMA0_RX_RING_EXT(0), PREFETCH(0x0000, 0x4));
    mt_wr(d, MT_WFDMA0_RX_RING_EXT(1), PREFETCH(0x0040, 0x4));
    mt_wr(d, MT_WFDMA0_RX_RING_EXT(2), PREFETCH(0x0080, 0x4));
    mt_wr(d, MT_WFDMA0_RX_RING_EXT(3), PREFETCH(0x00c0, 0x4));

    mt_wr(d, MT_WFDMA0_TX_RING_EXT(0), PREFETCH(0x0100, 0x10));
    mt_wr(d, MT_WFDMA0_TX_RING_EXT(1), PREFETCH(0x0200, 0x10));
    mt_wr(d, MT_WFDMA0_TX_RING_EXT(2), PREFETCH(0x0300, 0x10));
    mt_wr(d, MT_WFDMA0_TX_RING_EXT(3), PREFETCH(0x0400, 0x10));
    mt_wr(d, MT_WFDMA0_TX_RING_EXT(15), PREFETCH(0x0500, 0x4));
    mt_wr(d, MT_WFDMA0_TX_RING_EXT(16), PREFETCH(0x0540, 0x4));
#undef PREFETCH
}

static void dma_enable(struct mt_dev *d)
{
    u32 cfg;

    wfdma_prefetch(d);
    mt_wr(d, MT_WFDMA0_RST_DTX_PTR, 0xffffffffu);
    mt_wr(d, MT_WFDMA0_RST_DRX_PTR, 0xffffffffu);
    mt_wr(d, MT_WFDMA0_PRI_DLY_INT_CFG0, 0);

    cfg = mt_rr(d, MT_WFDMA0_GLO_CFG);
    cfg |= MT_WFDMA_CFG_TX_WB_DDONE | MT_WFDMA_CFG_FIFO_LE |
           MT_WFDMA_CFG_CLK_GAT_DIS | MT_WFDMA_CFG_OMIT_TX_INFO |
           MT_WFDMA_CFG_DMA_SIZE_3 | MT_WFDMA_CFG_FIFO_DIS_CHECK |
           MT_WFDMA_CFG_RX_WB_DDONE | MT_WFDMA_CFG_DISP_CHAIN |
           MT_WFDMA_CFG_OMIT_RX_PFET2;
    mt_wr(d, MT_WFDMA0_GLO_CFG, cfg);
    mt_wr(d, MT_WFDMA0_GLO_CFG, cfg | MT_WFDMA_CFG_TX_DMA_EN |
                                  MT_WFDMA_CFG_RX_DMA_EN);

    /* mt7925_wfdma_setup */
    mt_rmw(d, MT_UWFDMA0_GLO_CFG_EXT1, BIT(28), BIT(28));
    mt_rmw(d, MT_WFDMA0_INT_RX_PRI, 0x0f00, 0x0f00);
    mt_rmw(d, MT_WFDMA0_INT_TX_PRI, 0x7f00, 0x7f00);

    mt_rmw(d, MT_WFDMA_DUMMY_CR, BIT(1), BIT(1));

    /* mirror Linux irq_enable so WFDMA/MCU can report tx done/free */
    mt_wr(d, MT_WFDMA0_HOST_INT_ENA,
          MT7925_INT_TX_ALL | MT7925_INT_RX_ALL | MT7925_INT_MCU_CMD);
    mt_rmw(d, MT_MCU2HOST_SW_INT_ENA, BIT(0), BIT(0));
}

int mt_dma_alloc_rings(struct mt_dev *d)
{
    ewokos_addr_t pa;

    dma_disable(d);

    ring_reset(d, &d->tx_data, MT7925_TX_RING_SIZE,
               MT_WFDMA0_TX_RING_BASE + 0 * MT_RING_SIZE, MT_TX_SLOT_FRAME_SIZE);
    mt_wr(d, MT_WFDMA0_TX_RING_EXT(0), 0x4);
    ring_reset(d, &d->tx_mcu, MT7925_TX_MCU_RING_SIZE,
               MT_WFDMA0_TX_RING_BASE + 15 * MT_RING_SIZE, MT_MCU_BUF_SIZE);
    ring_reset(d, &d->tx_fwdl, MT7925_TX_FWDL_RING_SIZE,
               MT_WFDMA0_TX_RING_BASE + 16 * MT_RING_SIZE, MT_MCU_BUF_SIZE);
    ring_reset(d, &d->rx_mcu, MT7925_RX_MCU_RING_SIZE,
               MT_WFDMA0_RX_RING_BASE + 0 * MT_RING_SIZE, MT_RX_BUF_SIZE);
    ring_reset(d, &d->rx_data, MT7925_RX_RING_SIZE,
               MT_WFDMA0_RX_RING_BASE + 2 * MT_RING_SIZE, MT_RX_BUF_SIZE);
    if (!d->tx_data.desc || !d->tx_mcu.desc || !d->tx_fwdl.desc ||
        !d->rx_mcu.desc || !d->rx_data.desc)
        return -1;

    d->txwi_pool = mt_dma_alloc_region(d, MT_TX_SLOTS * MT_TXWI_SIZE, &pa);
    d->txwi_pool_pa = pa;
    d->frame_pool = mt_dma_alloc_region(d, MT_TX_SLOTS * MT_TX_SLOT_FRAME_SIZE, &pa);
    d->frame_pool_pa = pa;
    d->mcu_tx_buf = mt_dma_alloc_region(d, 8192, &pa);
    d->mcu_tx_pa = pa;
    d->fwdl_buf = mt_dma_alloc_region(d, MT_MCU_BUF_SIZE, &pa);
    d->fwdl_pa = pa;
    if (!d->txwi_pool || !d->frame_pool || !d->mcu_tx_buf || !d->fwdl_buf)
        return -1;

    rx_ring_fill(d, &d->rx_mcu);
    rx_ring_fill(d, &d->rx_data);
    if (!d->rx_mcu.bufs || !d->rx_data.bufs)
        return -1;

    dma_enable(d);
    return 0;
}

/* ---------------- ring helpers ---------------- */

static int ring_tx_idle(struct mt_dev *d, struct mt_ring *r, int ms)
{
    int i;
    for (i = 0; i < ms * 10; i++) {
        u32 dma_idx = mt_rr(d, r->ring_addr + 0x0c);
        if (dma_idx == r->head) {
            r->tail = r->head;
            return 0;
        }
        usleep(100);
    }
    return -1;
}

int mt_ring_send_raw(struct mt_dev *d, struct mt_ring *r, u32 pa, u32 len,
                     bool wait_idle)
{
    volatile struct mt_desc *desc;

    if (ring_tx_idle(d, r, 200) != 0) {
        brcm_log("mt: tx ring %08x stuck\n", (unsigned)r->ring_addr);
        return -1;
    }
    desc = &r->desc[r->head];
    desc->buf0 = pa;
    desc->buf1 = 0;
    desc->info = 0;
    desc->ctrl = MT_FP(MT_DMA_CTL_SD_LEN0, len) | MT_DMA_CTL_LAST_SEC0;
    __sync_synchronize();
    r->head = (r->head + 1) % r->ndesc;
    mt_wr(d, r->ring_addr + 0x08, r->head);
    __sync_synchronize();
    if (wait_idle)
        return ring_tx_idle(d, r, 1000);
    return 0;
}

void mt_rx_reap(struct mt_dev *d, struct mt_ring *r, int budget,
                void (*cb)(struct mt_dev *, const u8 *, u32))
{
    u32 dma_idx, t, i, done = 0;

    if (!r || !r->desc || !r->bufs)
        return;
    dma_idx = mt_rr(d, r->ring_addr + 0x0c);
    t = r->tail;
    while (t != dma_idx && (int)done < budget) {
        volatile struct mt_desc *desc = &r->desc[t];
        u32 ctrl = desc->ctrl;
        u32 len = MT_FG(MT_DMA_CTL_SD_LEN0, ctrl);
        if (ctrl & MT_DMA_CTL_DMA_DONE) {
            const u8 *buf = r->bufs + (ewokos_addr_t)t * r->buf_size;
            cb(d, buf, len);
        }
        t = (t + 1) % r->ndesc;
        done++;
        if (t == dma_idx)
            dma_idx = mt_rr(d, r->ring_addr + 0x0c);
    }
    if (!done)
        return;
    r->tail = t;
    for (i = 0; i < done; i++) {
        u32 h = r->head;
        volatile struct mt_desc *hd = &r->desc[h];
        hd->buf0 = (u32)(r->bufs_pa + (ewokos_addr_t)h * r->buf_size);
        hd->buf1 = 0;
        hd->info = 0;
        hd->ctrl = MT_FP(MT_DMA_CTL_SD_LEN0, r->buf_size);
        r->head = (h + 1) % r->ndesc;
    }
    __sync_synchronize();
    mt_wr(d, r->ring_addr + 0x08, r->head);
}

/* ---------------- data TX slot pool ---------------- */

int mt_tx_slot_get(struct mt_dev *d, u8 **txwi, ewokos_addr_t *txwi_pa,
                   u8 **frame, ewokos_addr_t *frame_pa)
{
    int i;
    mt_tx_reap(d);
    for (i = 0; i < MT_TX_SLOTS; i++) {
        if (!d->tx_slot_busy[i]) {
            d->tx_slot_busy[i] = 1;
            *txwi = d->txwi_pool + (ewokos_addr_t)i * MT_TXWI_SIZE;
            *txwi_pa = d->txwi_pool_pa + (ewokos_addr_t)i * MT_TXWI_SIZE;
            *frame = d->frame_pool + (ewokos_addr_t)i * MT_TX_SLOT_FRAME_SIZE;
            *frame_pa = d->frame_pool_pa + (ewokos_addr_t)i * MT_TX_SLOT_FRAME_SIZE;
            return i;
        }
    }
    return -1;
}

void mt_tx_slot_put(struct mt_dev *d, int slot)
{
    if (slot >= 0 && slot < MT_TX_SLOTS)
        d->tx_slot_busy[slot] = 0;
}

int mt_tx_slot_kick(struct mt_dev *d, int slot)
{
    struct mt_ring *r = &d->tx_data;
    ewokos_addr_t txwi_pa = d->txwi_pool_pa + (ewokos_addr_t)slot * MT_TXWI_SIZE;
    volatile struct mt_desc *desc;

    /* one in-flight TX descriptor per slot; ring tail tracks completions */
    mt_tx_reap(d);
    {
        u32 used = (r->head + r->ndesc - r->tail) % r->ndesc;
        if (used + 2 >= r->ndesc) {
            mt_tx_slot_put(d, slot);
            return -1;
        }
    }
    desc = &r->desc[r->head];
    desc->buf0 = (u32)txwi_pa;
    desc->buf1 = 0;
    desc->info = 0;
    desc->ctrl = MT_FP(MT_DMA_CTL_SD_LEN0, MT_TXWI_SIZE) | MT_DMA_CTL_LAST_SEC0;
    d->slot_of_desc[r->head] = (u16)slot;
    __sync_synchronize();
    r->head = (r->head + 1) % r->ndesc;
    mt_wr(d, r->ring_addr + 0x08, r->head);
    __sync_synchronize();
    return 0;
}

void mt_tx_reap(struct mt_dev *d)
{
    struct mt_ring *r = &d->tx_data;
    u32 dma_idx;

    if (!r->desc)
        return;
    dma_idx = mt_rr(d, r->ring_addr + 0x0c);
    while (r->tail != dma_idx) {
        r->tail = (r->tail + 1) % r->ndesc;
        if (r->tail == dma_idx)
            break;
    }
}
