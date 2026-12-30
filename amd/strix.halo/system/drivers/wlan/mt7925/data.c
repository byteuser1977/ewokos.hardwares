/* MT7925 802.3 <-> 802.11 data path and raw management TX. */
#include "mt7925.h"
#include "utils/qbuf.h"
#include <ewoksys/kernel_tic.h>

#include <string.h>

#define RXQ_FRAMES   256
#define RXQ_FRAME_SZ 1600
#define ETH_P_EAPOL  0x888e

static bool log_icmp(const char *dir, const u8 *eth, u32 len)
{
    u32 ihl;
    const u8 *ic;
    static int n;

    if (len < 34)
        return false;
    if (eth[12] != 0x08 || eth[13] != 0x00 || (eth[14] >> 4) != 4)
        return false;
    ihl = (u32)(eth[14] & 0x0f) * 4u;
    if (ihl < 20 || len < 14 + ihl + 8 || eth[23] != 1)
        return false;
    ic = eth + 14 + ihl;
    if (n < 24) {
        n++;
        brcm_log("mt: icmp %s t=%u type=%u id=%u seq=%u len=%u\n",
                 dir, (unsigned)kernel_tic_ms(0), (unsigned)ic[0],
                 (unsigned)(ic[4] | (ic[5] << 8)),
                 (unsigned)(ic[6] | (ic[7] << 8)), (unsigned)len);
    }
    return true;
}

static u8 slot_icmp[MT_TX_SLOTS];
static u32 slot_icmp_ms[MT_TX_SLOTS];
static bool g_tx_icmp;

static queue_buffer_t *rxq;

static void fast_copy(u8 *dst, const u8 *src, u32 bytes)
{
#if defined(__x86_64__)
    if (bytes >= 16) {
        const void *s = src;
        void *d = dst;
        u64 n = bytes >> 4;
        __asm__ __volatile__(
            "1:\n\t"
            "movdqu (%0), %%xmm0\n\t"
            "movdqu %%xmm0, (%1)\n\t"
            "add $16, %0\n\t"
            "add $16, %1\n\t"
            "dec %2\n\t"
            "jnz 1b\n\t"
            : "+r"(s), "+r"(d), "+r"(n)
            :: "xmm0", "memory");
        bytes &= 15u;
        src += (u32)((const u8 *)s - src);
        dst += (u32)((const u8 *)d - dst);
    }
#endif
    while (bytes--)
        *dst++ = *src++;
}

void mt_data_poll(struct mt_dev *d)
{
    mt_tx_reap(d);
    mt_rx_reap(d, &d->rx_data, 128, mt_data_rx_packet);
}

int mt_data_init(struct mt_dev *d)
{
    (void)d;
    if (!rxq)
        rxq = queue_buffer_alloc(RXQ_FRAMES, RXQ_FRAME_SZ);
    return rxq ? 0 : -1;
}

int mt_data_rx_pending(void)
{
    return rxq ? queue_buffer_check(rxq) : 0;
}

int mt_data_rx_pop(u8 *buf, int size)
{
    if (!rxq)
        return -1;
    return queue_buffer_pop(rxq, buf, size);
}

static void put16(u8 *p, u16 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

static void put32(u8 *p, u32 v)
{
    memcpy(p, &v, 4);
}

/* Build the 32-byte TXWI + 32-byte HW TXP into slot buffers.
 * hdr_format: 0=802.3, 2=802.11. Returns 0 on success. */
static int tx_build_and_kick(struct mt_dev *d, const u8 *frame, u32 len,
                             u16 wcid, u8 hdr_format, u8 hdr_info,
                             u8 q_idx, u8 tid, u8 eth_8023,
                             u8 frame_type, u8 sub_type,
                             bool fixed_rate, u8 rate_idx,
                             bool protect, bool bcm, bool hw_amsdu)
{
    u8 *txwi, *fbuf;
    ewokos_addr_t txwi_pa, frame_pa;
    u32 txd0, txd1, txd2, txd3, txd6;
    bool icmp = g_tx_icmp;
    int slot = mt_tx_slot_get(d, &txwi, &txwi_pa, &fbuf, &frame_pa);

    g_tx_icmp = false;
    if (slot < 0) {
        static int sfail;
        if (sfail < 4) {
            sfail++;
            brcm_log("mt: tx slot exhausted\n");
        }
        return -1;
    }
    if (len > MT_TX_SLOT_FRAME_SIZE) {
        mt_tx_slot_put(d, slot);
        return -1;
    }
    slot_icmp[slot] = 0;
    if (icmp) {
        slot_icmp[slot] = 1;
        slot_icmp_ms[slot] = kernel_tic_ms(0);
    }
    fast_copy(fbuf, frame, len);
    memset(txwi, 0, MT_TXWI_SIZE);

    txd0 = ((len + 32) & 0xffff) | ((u32)q_idx << 25);
    txd1 = (wcid & 0xfff) | ((u32)hdr_format << 14) |
           ((u32)hdr_info << 16) | ((u32)tid << 21) |
           (eth_8023 ? MT_TXD1_ETH_802_3 : 0) |
           (fixed_rate ? MT_TXD1_FIXED_RATE : 0);
    txd2 = ((u32)frame_type << 4) | sub_type;
    txd3 = (15u << 11) | (protect ? MT_TXD3_PROTECT_FRAME : 0) |
           (bcm ? MT_TXD3_BCM : 0) |
           (hw_amsdu ? MT_TXD3_HW_AMSDU : 0);
    if (fixed_rate)
        txd3 |= BIT(28);            /* BA_DISABLE */
    txd6 = MT_TXD6_DAS | (1u << 4) | MT_TXD6_DIS_MAT;
    if (fixed_rate)
        txd6 |= (u32)rate_idx << 16;

    put32(txwi + 0, txd0);
    put32(txwi + 4, txd1);
    put32(txwi + 8, txd2);
    put32(txwi + 12, txd3);
    put32(txwi + 16, 0);
    put32(txwi + 20, 1);            /* TXD5 pid = NO_SKB (1) */
    put32(txwi + 24, txd6);
    put32(txwi + 28, 0);

    /* HW TXP (mt76_connac_hw_txp) */
    put16(txwi + 32, (u16)(0x8000 | (slot & 0x7fff)));
    put16(txwi + 34, 0);
    put16(txwi + 36, 0);
    put16(txwi + 38, 0);
    put32(txwi + 40, (u32)frame_pa);
    put16(txwi + 44, (u16)((len & 0xfff) | 0x8000));
    put16(txwi + 46, 0);
    put32(txwi + 48, 0);
    put32(txwi + 52, 0);
    put16(txwi + 56, 0);
    put16(txwi + 58, 0);
    put32(txwi + 60, 0);
    __sync_synchronize();

    if (mt_tx_slot_kick(d, slot) != 0)
        return -1;
    {
        static int txcnt;
        if (hdr_format == MT_HDR_FORMAT_802_3 && txcnt < 6) {
            txcnt++;
            brcm_log("mt: tx data len=%u slot=%d txd0=%08x txd1=%08x txd2=%08x txd3=%08x txd6=%08x txp0=%08x/%04x dma=%u h=%u t=%u\n",
                     (unsigned)len, slot, (unsigned)txd0, (unsigned)txd1,
                     (unsigned)txd2, (unsigned)txd3, (unsigned)txd6,
                     (unsigned)((u32)frame_pa), (unsigned)((len & 0xfff) | 0x8000),
                     (unsigned)mt_rr(d, d->tx_data.ring_addr + 0x0c),
                     (unsigned)d->tx_data.head, (unsigned)d->tx_data.tail);
        }
    }
    (void)txwi_pa;
    return 0;
}

/* Management / control 802.11 frame TX (auth, assoc, deauth). */
int mt_data_tx_mgmt(struct mt_dev *d, const u8 *frame, u32 len)
{
    u16 fc;
    u8 ftype, fsub, hdrlen = 24;
    u8 rate_idx = d->cur_ap.band ? 18 : 14;

    if (len < 24 || len > 1600)
        return -1;
    fc = get_unaligned_le16(frame);
    ftype = (u8)((fc & 0x000c) >> 2);
    fsub = (u8)((fc & 0x00f0) >> 4);
    if (ftype == 0 && (fc & 0x0080))     /* QoS mgmt? keep base */
        hdrlen = 24;
    return tx_build_and_kick(d, frame, len, d->bss_wcid,
                             MT_HDR_FORMAT_802_11, hdrlen / 2,
                             0x10, 0,    /* q_idx ALT X0, tid normal */
                             0, ftype, fsub, true, rate_idx,
                             false, (frame[4] & 1) != 0, false);
}

static int tx_eth(struct mt_dev *d, const u8 *eth, u32 len, bool protect)
{
    u16 ethertype;
    u8 subtype;

    if (len < 14)
        return -1;
    ethertype = (u16)((eth[12] << 8) | eth[13]);
    subtype = (d->cur_ap.ht_supported || d->cur_ap.vht_supported) ? 8 : 0;
    return tx_build_and_kick(d, eth, len, d->sta_wcid,
                             MT_HDR_FORMAT_802_3, 0,
                             1, 0,    /* q_idx BE = 1, tid 0 */
                             ethertype >= 0x0600,
                             2, subtype,
                             false, 0, protect,
                             (eth[0] & 1) != 0, false);
}

int mt_data_tx(struct mt_dev *d, const void *ethp, u32 len)
{
    const u8 *eth = (const u8 *)ethp;
    u8 frame[1600];
    u8 *p = frame;
    u16 fc;

    if (d->state != MT_STATE_CONNECTED || len < 14)
        return -1;
    if (len + 20 > sizeof(frame))
        return -2;
    g_tx_icmp = log_icmp("tx", eth, len);
    fc = 0x0188;                    /* QoS Data, ToDS */
    if (d->pairwise_key_set)
        fc |= 0x4000;               /* Protected */
    put16(p, fc);
    put16(p + 2, 0);
    memcpy(p + 4, d->cur_ap.bssid, 6);      /* addr1 = RA = BSSID */
    memcpy(p + 10, d->mac, 6);              /* addr2 = TA */
    memcpy(p + 16, eth, 6);                 /* addr3 = DA */
    put16(p + 22, (u16)((d->data_seq++ & 0xfff) << 4));
    put16(p + 24, 0);                       /* QoS control, TID 0 */
    p[26] = 0xaa; p[27] = 0xaa; p[28] = 0x03;
    p[29] = p[30] = p[31] = 0;
    p[32] = eth[12]; p[33] = eth[13];
    memcpy(p + 34, eth + 14, len - 14);
    {
        int r = tx_build_and_kick(d, frame, len + 20, d->sta_wcid,
                                  MT_HDR_FORMAT_802_11, 13,
                                  1, 0, 0, 2, 8,
                                  false, 0, d->pairwise_key_set,
                                  false, false);
        static int txcnt;
        if (txcnt < 12) {
            txcnt++;
            brcm_log("mt: data tx len=%u type=%02x%02x da=%02x:%02x:%02x:%02x:%02x:%02x prot=%d r=%d dma=%u h=%u t=%u\n",
                     (unsigned)len, eth[12], eth[13],
                     eth[0],eth[1],eth[2],eth[3],eth[4],eth[5],
                     d->pairwise_key_set ? 1 : 0, r,
                     (unsigned)mt_rr(d, d->tx_data.ring_addr + 0x0c),
                     (unsigned)d->tx_data.head, (unsigned)d->tx_data.tail);
        }
        return r == 0 ? (int)len : -3;
    }
}

int mt_data_tx_writable(struct mt_dev *d)
{
    int i;
    if (d->state != MT_STATE_CONNECTED)
        return 0;
    (void)i;
    return 1;
}

/* unprotected EAPOL TX during 4-way handshake, raw 802.11 Data ToDS */
int mt_data_tx_eapol(struct mt_dev *d, const u8 *eth, u32 len)
{
    u8 frame[1600];
    u8 *p = frame;
    u32 elen = len - 14;

    if (len < 14 || elen + 34 > sizeof(frame))
        return -1;
    put16(p, 0x0188);               /* QoS Data, ToDS */
    put16(p + 2, 0);
    memcpy(p + 4, d->cur_ap.bssid, 6);      /* addr1 = RA = BSSID */
    memcpy(p + 10, d->mac, 6);              /* addr2 = TA */
    memcpy(p + 16, eth, 6);                 /* addr3 = DA = AP BSSID */
    put16(p + 22, (u16)((d->data_seq++ & 0xfff) << 4));
    put16(p + 24, 0);                       /* QoS control */
    p[26] = 0xaa; p[27] = 0xaa; p[28] = 0x03;
    p[29] = p[30] = p[31] = 0;
    p[32] = eth[12]; p[33] = eth[13];
    memcpy(p + 34, eth + 14, elen);
    return tx_build_and_kick(d, frame, 34 + elen, d->sta_wcid,
                             MT_HDR_FORMAT_802_11, 13,
                             1, 0, 0, 2, 8,
                             false, 0, false, false, false);
}

/* ---------------- RX ---------------- */

static void rx_mgmt(struct mt_dev *d, const u8 *f, u32 len, s8 rssi)
{
    u16 fc = get_unaligned_le16(f);
    u8 fsub = (u8)((fc & 0x00f0) >> 4);

    if (fsub == 0x08 || fsub == 0x05)   /* beacon / probe response */
        mt_mlme_scan_result(d, f, len, rssi);
    mt_mlme_rx_mgmt(d, f, len, rssi);
}

static void rx_data_80211(struct mt_dev *d, const u8 *f, u32 len)
{
    u16 fc = get_unaligned_le16(f);
    u32 hdrlen = 24;
    u32 snap;
    u16 ethertype;
    u8 eth[1600];
    const u8 *payload;
    u32 plen;

    if ((fc & 0x000c) != 0x0008)
        return;
    if (!(fc & 0x0200) || (fc & 0x0100))    /* FromDS only */
        return;
    if (memcmp(f + 4, d->mac, 6) && (f[4] & 1) != 1)
        return;
    if (fc & 0x0080)                        /* QoS data */
        hdrlen += 2;
    if (len < hdrlen)
        return;

    payload = f + hdrlen;
    plen = len - hdrlen;
    /* software path for protected frames if hw did not strip CCMP */
    if (fc & 0x0040) {
        if (plen < 8 + 8)
            return;
        payload += 8;
        plen -= 16;
    }
    snap = 0;
    if (plen < 8)
        return;
    if (payload[0] != 0xaa || payload[1] != 0xaa || payload[2] != 0x03)
        return;
    ethertype = (u16)((payload[6] << 8) | payload[7]);
    if (ethertype == ETH_P_EAPOL) {
        brcm_log("mt: rx eapol sw80211 len=%u\n", (unsigned)(plen - 8));
        mt_mlme_rx_eapol(d, payload + 8, plen - 8);
        return;
    }
    if (d->state != MT_STATE_CONNECTED)
        return;
    if (14 + plen - 8 > sizeof(eth))
        return;
    memcpy(eth, f + 4, 6);
    memcpy(eth + 6, f + 16, 6);
    eth[12] = (u8)(ethertype >> 8);
    eth[13] = (u8)ethertype;
    memcpy(eth + 14, payload + 8, plen - 8);
    if (rxq)
        queue_buffer_push(rxq, eth, 14 + plen - 8);
    (void)snap;
}

static void free_tx_slot(struct mt_dev *d, u32 m)
{
    if (m >= MT_TX_SLOTS)
        return;
    d->tx_slot_busy[m] = 0;
    if (slot_icmp[m]) {
        u32 now = kernel_tic_ms(0);
        slot_icmp[m] = 0;
        brcm_log("mt: icmp txfree t=%u slot=%u dt=%u\n",
                 (unsigned)now, (unsigned)m,
                 (unsigned)(now - slot_icmp_ms[m]));
    }
}

void mt_rx_tx_free(struct mt_dev *d, const u8 *pkt, u32 len)
{
    u32 tf0, total, count = 0;
    const u8 *p;
    const u8 *end = pkt + len;

    if (len < 8)
        return;
    tf0 = (u32)pkt[0] | ((u32)pkt[1] << 8) | ((u32)pkt[2] << 16) |
          ((u32)pkt[3] << 24);
    total = (tf0 >> 16) & 0x3ff;
    {
        static int tfc;
        if (tfc < 6) {
            tfc++;
            brcm_log("mt: txfree type=%u len=%u tf0=%08x tf1=%08x total=%u info=%02x%02x%02x%02x,%02x%02x%02x%02x,%02x%02x%02x%02x\n",
                     (unsigned)((tf0 >> 27) & 0x1f), (unsigned)len,
                     (unsigned)tf0,
                     (unsigned)((u32)pkt[4] | ((u32)pkt[5] << 8) |
                                ((u32)pkt[6] << 16) | ((u32)pkt[7] << 24)),
                     (unsigned)total,
                     len > 8 ? pkt[8] : 0, len > 9 ? pkt[9] : 0,
                     len > 10 ? pkt[10] : 0, len > 11 ? pkt[11] : 0,
                     len > 12 ? pkt[12] : 0, len > 13 ? pkt[13] : 0,
                     len > 14 ? pkt[14] : 0, len > 15 ? pkt[15] : 0,
                     len > 16 ? pkt[16] : 0, len > 17 ? pkt[17] : 0,
                     len > 18 ? pkt[18] : 0, len > 19 ? pkt[19] : 0);
        }
    }
    p = pkt + 8;
    while (count < total && p + 4 <= end) {
        u32 info = (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
                   ((u32)p[3] << 24);
        p += 4;
        if (info & 0x80000000u)     /* wcid pair */
            continue;
        if (info & 0x40000000u)     /* header stats */
            continue;
        {
            u32 m0 = info & 0x7fff;
            u32 m1 = (info >> 15) & 0x7fff;
            if (m0 != 0x7fff) {
                free_tx_slot(d, m0);
                count++;
            }
            if (m1 != 0x7fff && count < total) {
                free_tx_slot(d, m1);
                count++;
            }
        }
    }
}

void mt_rx_txs(struct mt_dev *d, const u8 *pkt, u32 len)
{
    u32 off = 16;
    int n = 0;

    while (off + 48 <= len) {
        u32 txs0 = (u32)pkt[off] | ((u32)pkt[off+1] << 8) |
                   ((u32)pkt[off+2] << 16) | ((u32)pkt[off+3] << 24);
        u32 txs2 = (u32)pkt[off+8] | ((u32)pkt[off+9] << 8) |
                   ((u32)pkt[off+10] << 16) | ((u32)pkt[off+11] << 24);
        u32 txs3 = (u32)pkt[off+12] | ((u32)pkt[off+13] << 8) |
                   ((u32)pkt[off+14] << 16) | ((u32)pkt[off+15] << 24);
        u8 pid = (u8)(txs3 >> 24);
        u16 wcid = (u16)((txs2 >> 16) & 0xfff);
        u32 rate = txs0 & 0x7fff;
        u32 ackerr = (txs0 >> 16) & 7;
        if (pid >= 3 && (pid - 3) < MT_TX_SLOTS) {
            static int tlog;
            if (tlog < 24) {
                tlog++;
                brcm_log("mt: txs pid=%u wcid=%u rate=%04x mode=%u idx=%u nss=%u ackerr=%x\n",
                         (unsigned)pid, (unsigned)wcid, (unsigned)rate,
                         (unsigned)((rate >> 6) & 0xf),
                         (unsigned)(rate & 0x3f),
                         (unsigned)((rate >> 10) & 0xf), (unsigned)ackerr);
            }
            d->tx_slot_busy[pid - 3] = 0;
        }
        off += 48;
        n++;
    }
    (void)n;
}

void mt_data_rx_packet(struct mt_dev *d, const u8 *pkt, u32 len)
{
    u32 rxd0, rxd1, rxd2, rxd3;
    u32 type, flag;
    u32 hdr_gap = 32;
    u8 remove_pad;
    bool hdr_trans;
    s8 rssi = 0;

    if (len < 4)
        return;
    rxd0 = (u32)pkt[0] | ((u32)pkt[1] << 8) | ((u32)pkt[2] << 16) |
           ((u32)pkt[3] << 24);
    type = (rxd0 >> 27) & 0x1f;
    flag = (rxd0 >> 16) & 0xf;
    if (type == 6) {                /* TXRX_NOTIFY / tx free */
        mt_rx_tx_free(d, pkt, len);
        return;
    }
    if (type == 0) {
        mt_rx_txs(d, pkt, len);
        return;
    }
    if (len < 32)
        return;
    rxd1 = (u32)pkt[4] | ((u32)pkt[5] << 8) | ((u32)pkt[6] << 16) |
           ((u32)pkt[7] << 24);
    rxd2 = (u32)pkt[8] | ((u32)pkt[9] << 8) | ((u32)pkt[10] << 16) |
           ((u32)pkt[11] << 24);
    rxd3 = (u32)pkt[12] | ((u32)pkt[13] << 8) | ((u32)pkt[14] << 16) |
           ((u32)pkt[15] << 24);
    if (type != 2 && type != 8) {
        if (type == 7 && flag == 1)
            type = 8;               /* NORMAL_MCU */
        else if (((rxd0 >> 16) & 0x380f) == 0x3801)
            type = 2;               /* SW frame */
        else
            return;
    }
    {
        static int dbg_cnt;
        if (dbg_cnt < 3) {
            dbg_cnt++;
            brcm_log("mt: rx pkt len=%u rxd0=%08x t=%u f=%u r1=%08x r2=%08x r3=%08x\n",
                     (unsigned)len, (unsigned)rxd0, (unsigned)type,
                     (unsigned)flag, (unsigned)rxd1, (unsigned)rxd2, (unsigned)rxd3);
        }
    }
    (void)flag;
    if (rxd2 & BIT(23))                     /* AMSDU_ERR */
        return;
    if (rxd2 & BIT(24))                     /* MAX_LEN_ERROR */
        return;
    if (rxd3 & BIT(24))                     /* FCS_ERR */
        return;
    if (rxd1 & BIT(25)) {                   /* ICV_ERR */
        brcm_log("mt: rx icv err\n");
        return;
    }

    remove_pad = (u8)((rxd2 >> 13) & 7);
    hdr_trans = (rxd2 & BIT(7)) != 0;

    if (rxd1 & BIT(19))                     /* GROUP_4 */
        hdr_gap += 16;
    if (rxd1 & BIT(16))                     /* GROUP_1 */
        hdr_gap += 16;
    if (rxd1 & BIT(17))                     /* GROUP_2 */
        hdr_gap += 16;
    if (rxd1 & BIT(18)) {                   /* GROUP_3 (P-RXV) */
        u32 v3;
        const u8 *rxv = pkt + hdr_gap;
        if (hdr_gap + 16 <= len) {
            v3 = (u32)rxv[12] | ((u32)rxv[13] << 8) |
                 ((u32)rxv[14] << 16) | ((u32)rxv[15] << 24);
            {
                u8 r0 = (u8)v3, r1 = (u8)(v3 >> 8), r2 = (u8)(v3 >> 16),
                   r3 = (u8)(v3 >> 24);
                int best = -127;
                if (r0 && r0 != 0xff) { int x = ((int)r0 - 220) / 2; if (x > best) best = x; }
                if (r1 && r1 != 0xff) { int x = ((int)r1 - 220) / 2; if (x > best) best = x; }
                if (r2 && r2 != 0xff) { int x = ((int)r2 - 220) / 2; if (x > best) best = x; }
                if (r3 && r3 != 0xff) { int x = ((int)r3 - 220) / 2; if (x > best) best = x; }
                rssi = (s8)best;
            }
        }
        hdr_gap += 16;
        if (rxd1 & BIT(20))                 /* GROUP_5 */
            hdr_gap += 96;
    }
    hdr_gap += 2 * remove_pad;
    if (hdr_gap >= len)
        return;

    if (hdr_trans && !(rxd2 & BIT(25))) {
        const u8 *eth = pkt + hdr_gap;
        u32 elen = len - hdr_gap;
        u16 ethertype;

        if (elen < 14)
            return;
        ethertype = (u16)((eth[12] << 8) | eth[13]);
        if (ethertype == ETH_P_EAPOL) {
            brcm_log("mt: rx eapol hdr_trans len=%u\n", (unsigned)(elen - 14));
            mt_mlme_rx_eapol(d, eth + 14, elen - 14);
            return;
        }
        log_icmp("rx", eth, elen);
        {
            static int rxcnt;
            if (rxcnt < 8) {
                rxcnt++;
                brcm_log("mt: rx eth len=%u type=%04x da=%02x:%02x:%02x:%02x:%02x:%02x sa=%02x:%02x:%02x:%02x:%02x:%02x\n",
                         (unsigned)elen, (unsigned)ethertype,
                         eth[0],eth[1],eth[2],eth[3],eth[4],eth[5],
                         eth[6],eth[7],eth[8],eth[9],eth[10],eth[11]);
            }
        }
        if (d->state != MT_STATE_CONNECTED)
            return;
        if (elen > 1514)
            return;
        if (rxq) {
            if (!queue_buffer_push(rxq, (u8 *)eth, (int)elen)) {
                static int drops;
                drops++;
                if (drops <= 8 || (drops % 500) == 0)
                    brcm_log("mt: rxq drop n=%d len=%u\n", drops, (unsigned)elen);
            } else {
                d->rx_seq++;
            }
        }
        return;
    }

    {
        const u8 *f = pkt + hdr_gap;
        u32 flen = len - hdr_gap;
        u16 fc;
        static int dbg2;
        if (flen < 24)
            return;
        fc = get_unaligned_le16(f);
        if (dbg2 < 4) {
            dbg2++;
            brcm_log("mt: frm gap=%u flen=%u fc=%04x\n",
                     (unsigned)hdr_gap, (unsigned)flen, (unsigned)fc);
        }
        if ((fc & 0x000c) == 0) {
            rx_mgmt(d, f, flen, rssi);
        } else if ((fc & 0x000c) == 0x0008) {
            rx_data_80211(d, f, flen);
        }
    }
}
