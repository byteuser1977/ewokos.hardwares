/* MT7925 MCU command transport and command builders. */
#include "mt7925.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---------------- command header helpers ---------------- */

#define __MCU_CMD_FIELD_WM     BIT(20)

/* UNI command ids */
#define CMD_DEV_INFO_UPDATE    0x01
#define CMD_BSS_INFO_UPDATE    0x02
#define CMD_STA_REC_UPDATE     0x03
#define CMD_EDCA_UPDATE        0x04
#define CMD_BAND_CONFIG        0x08
#define CMD_WSYS_CONFIG        0x0b
#define CMD_CHIP_CONFIG        0x0e
#define CMD_SET_DOMAIN_INFO    0x15
#define CMD_SCAN_REQ           0x16
#define CMD_ROC                0x27
#define CMD_EFUSE_CTRL         0x2d

static u8 next_seq(struct mt_dev *d)
{
    u8 seq = ++d->mcu_seq & 0xf;
    if (!seq)
        seq = ++d->mcu_seq & 0xf;
    return seq;
}

static int mcu_send_common(struct mt_dev *d, u32 cmd, const void *data,
                           u32 len, bool wait)
{
    u8 *buf = d->mcu_tx_buf;
    u32 txd_len, total;
    u8 seq = next_seq(d);
    bool is_uni = (cmd & __MCU_CMD_FIELD_UNI) != 0;

    txd_len = is_uni ? sizeof(struct mt_mcu_uni_txd)
                     : sizeof(struct mt_mcu_txd);
    total = txd_len + len;
    if (!buf || total > 8192)
        return -1;
    memset(buf, 0, txd_len);

    if (is_uni) {
        struct mt_mcu_uni_txd *u = (struct mt_mcu_uni_txd *)buf;
        u->txd[0] = total |
                    MT_FP(MT_TXD0_PKT_FMT, MT_TX_TYPE_CMD) |
                    MT_FP(MT_TXD0_Q_IDX, MT_TX_MCU_PORT_RX_Q0);
        u->txd[1] = MT_FP(MT_TXD1_HDR_FORMAT, MT_HDR_FORMAT_CMD);
        u->len = (u16)(total - 32);
        u->cid = (u16)(cmd & 0xff);
        u->pkt_type = MCU_PKT_ID;
        u->seq = seq;
        u->s2d_index = MCU_S2D_H2N;
        u->option = (cmd & __MCU_CMD_FIELD_QUERY) ? 0x3 : 0x7;
        if ((cmd & 0xff) == CMD_CHIP_CONFIG || (cmd & 0xff) == 0x07)
            u->option &= ~1;
    } else {
        struct mt_mcu_txd *m = (struct mt_mcu_txd *)buf;
        u8 ext = (cmd >> 8) & 0xff;
        m->txd[0] = total |
                    MT_FP(MT_TXD0_PKT_FMT, MT_TX_TYPE_CMD) |
                    MT_FP(MT_TXD0_Q_IDX, MT_TX_MCU_PORT_RX_Q0);
        m->txd[1] = MT_FP(MT_TXD1_HDR_FORMAT, MT_HDR_FORMAT_CMD);
        m->len = (u16)(total - 32);
        m->pq_id = (u16)((MT_TX_PORT_IDX_MCU << 15) |
                         (MT_TX_MCU_PORT_RX_Q0 << 10));
        m->cid = cmd & 0xff;
        m->pkt_type = MCU_PKT_ID;
        m->ext_cid = ext;
        if (ext || (cmd & __MCU_CMD_FIELD_CE)) {
            m->set_query = (cmd & __MCU_CMD_FIELD_QUERY) ? MCU_Q_QUERY
                                                         : MCU_Q_SET;
            m->ext_cid_ack = ext ? 1 : 0;
        } else {
            m->set_query = MCU_Q_NA;
        }
        m->s2d_index = (cmd & __MCU_CMD_FIELD_WA) ? MCU_S2D_H2C
                                                  : MCU_S2D_H2N;
        m->seq = seq;
    }
    if (data && len)
        memcpy(buf + txd_len, data, len);
    __sync_synchronize();

    if (wait) {
        d->mcu_wait = true;
        d->mcu_wait_seq = seq;
        d->mcu_wait_cmd = cmd;
        d->mcu_status = -9999;
        d->mcu_rsp_done = false;
        d->mcu_rsp_len = 0;
    }
    if (mt_ring_send_raw(d, &d->tx_mcu, (u32)d->mcu_tx_pa, total,
                         wait ? false : true) != 0) {
        if (wait)
            d->mcu_wait = false;
        return -2;
    }
    if (!wait)
        return 0;
    if (mt_mcu_wait_rsp(d, 3000) != 0) {
        brcm_log("mt: mcu cmd %08x timeout\n", (unsigned)cmd);
        return -3;
    }
    return d->mcu_status;
}

int mt_mcu_send(struct mt_dev *d, u32 cmd, const void *data, u32 len, bool wait)
{
    return mcu_send_common(d, cmd, data, len, wait);
}

int mt_mcu_send_uni(struct mt_dev *d, u32 cmd, const void *data, u32 len,
                    bool wait)
{
    return mcu_send_common(d, cmd, data, len, wait);
}

int mt_mcu_fw_scatter(struct mt_dev *d, const void *data, u32 len)
{
    if (!d->fwdl_buf || len > MT_MCU_BUF_SIZE)
        return -1;
    memcpy(d->fwdl_buf, data, len);
    __sync_synchronize();
    return mt_ring_send_raw(d, &d->tx_fwdl, (u32)d->fwdl_pa, len, true);
}

/* ---------------- MCU RX event handling ---------------- */

static void mcu_rx_cb(struct mt_dev *d, const u8 *pkt, u32 len)
{
    mt_mcu_rx_packet(d, pkt, len);
}

void mt_mcu_poll_events(struct mt_dev *d)
{
    u32 sta = mt_rr(d, MT_WFDMA0_HOST_INT_STA);
    if (sta)
        mt_wr(d, MT_WFDMA0_HOST_INT_STA, sta);
    mt_rx_reap(d, &d->rx_mcu, 64, mcu_rx_cb);
}

int mt_mcu_wait_rsp(struct mt_dev *d, int timeout_ms)
{
    int waited;

    for (waited = 0; waited < timeout_ms * 10; waited++) {
        mt_rx_reap(d, &d->rx_mcu, 32, mcu_rx_cb);
        if (d->mcu_rsp_done) {
            d->mcu_wait = false;
            return 0;
        }
        usleep(100);
    }
    d->mcu_wait = false;
    return -1;
}

static u32 rd32p(const u8 *p)
{
    u32 v;
    memcpy(&v, p, 4);
    return v;
}

void mt_mcu_rx_packet(struct mt_dev *d, const u8 *pkt, u32 len)
{
    u32 rxd0, type, flag;
    u8 eid, seq, option;

    if (len < 4)
        return;
    rxd0 = rd32p(pkt);
    type = (rxd0 >> 27) & 0x1f;
    flag = (rxd0 >> 16) & 0xf;

    if (type == 6) {                    /* TXRX_NOTIFY / tx free */
        mt_rx_tx_free(d, pkt, len);
        return;
    }
    if (type == 0) {                    /* TXS */
        mt_rx_txs(d, pkt, len);
        return;
    }
    if ((type == 7 && flag == 1) || type == 2 || type == 8) {
        mt_data_rx_packet(d, pkt, len);
        return;
    }
    if (type != 7)
        return;                         /* not an MCU event */
    if (len < 44)
        return;

    eid = pkt[36];
    seq = pkt[37];
    option = pkt[38];

    if (option & MCU_UNI_CMD_UNSOLICITED_EVENT) {
        if (eid == MCU_UNI_EVENT_SCAN_DONE) {
            d->scan_done = true;
        } else if (eid == MCU_UNI_EVENT_BSS_BEACON_LOSS)
            brcm_log("mt: beacon loss event\n");
        else if (eid == 0x27 && len >= 52) {
            u32 off = 48;
            u32 rem = len - 48;
            while (rem >= 4) {
                u16 tag = (u16)(pkt[off] | (pkt[off + 1] << 8));
                u16 tlen = (u16)(pkt[off + 2] | (pkt[off + 3] << 8));
                if (tlen < 4 || tlen > rem)
                    break;
                if (tag == 0 && tlen >= 20) {
                    u8 status = pkt[off + 6];
                    u8 reqtype = pkt[off + 13];
                    u32 maxint = rd32p(pkt + off + 16);
                    brcm_log("mt: roc grant status=%u reqtype=%u max=%u\n",
                             (unsigned)status, (unsigned)reqtype, (unsigned)maxint);
                    if (status == 0)
                        d->roc_grant = true;
                }
                off += tlen;
                rem -= tlen;
            }
        } else if (eid == 0x2d && len >= 60) {
            static int tdc;
            u32 off = 48;
            while (off + 4 <= len) {
                u16 tag = (u16)(pkt[off] | (pkt[off + 1] << 8));
                u16 tlen = (u16)(pkt[off + 2] | (pkt[off + 3] << 8));
                if (tlen < 4 || off + tlen > len)
                    break;
                if (tag == 0 && tlen >= 32) {
                    u8 pid = pkt[off + 4];
                    u8 status = pkt[off + 5];
                    u8 wcid = pkt[off + 8];
                    if (tdc < 10) {
                        tdc++;
                        brcm_log("mt: txdone msg pid=%u status=%u wcid=%u\n",
                                 (unsigned)pid, (unsigned)status,
                                 (unsigned)wcid);
                    }
                    if (pid >= 3 && (pid - 3) < MT_TX_SLOTS)
                        d->tx_slot_busy[pid - 3] = 0;
                }
                off += tlen;
            }
        } else
            brcm_log("mt: event eid=%u len=%u\n", (unsigned)eid, (unsigned)len);
        return;
    }

    if (!d->mcu_wait || seq != d->mcu_wait_seq)
        return;
    {
        u32 cmd = d->mcu_wait_cmd;
        u32 cid = cmd & 0xff;
        bool is_uni = (cmd & __MCU_CMD_FIELD_UNI) != 0;

        if (!is_uni && (cid == MCU_CMD_PATCH_SEM_CONTROL ||
                        cid == MCU_CMD_PATCH_FINISH_REQ)) {
            d->mcu_status = pkt[40];
            d->mcu_rsp_len = 0;
        } else if (is_uni && (cid == CMD_DEV_INFO_UPDATE ||
                              cid == CMD_BSS_INFO_UPDATE ||
                              cid == CMD_STA_REC_UPDATE)) {
            if (len < 44 + 8) {
                brcm_log("mt: short uni rsp cmd=%08x len=%u\n",
                         (unsigned)cmd, (unsigned)len);
                d->mcu_status = -2;
            } else {
                u32 ev_cid = pkt[44];
                u32 st = rd32p(pkt + 48);
                d->mcu_last_cid = ev_cid;
                if (ev_cid != cid) {
                    brcm_log("mt: cid mismatch cmd=%08x ev=%u\n",
                             (unsigned)cmd, (unsigned)ev_cid);
                    return;             /* keep waiting */
                }
                d->mcu_status = (int)st;
            }
            d->mcu_rsp_len = 0;
        } else {
            u32 plen = len > 44 ? len - 44 : 0;
            if (d->mcu_rsp && d->mcu_rsp_cap) {
                u32 n = plen;
                if (n > d->mcu_rsp_cap)
                    n = d->mcu_rsp_cap;
                memcpy(d->mcu_rsp, pkt + 44, n);
                d->mcu_rsp_len = n;
            }
            d->mcu_status = 0;
        }
        d->mcu_rsp_done = true;
        d->mcu_wait = false;
    }
}

/* ---------------- power ownership ---------------- */

int mt_fw_own(struct mt_dev *d)
{
    int i;

    for (i = 0; i < 10; i++) {
        mt_wr(d, MT_CONN_ON_LPCTL, BIT(0));     /* PCIE_LPCR_HOST_SET_OWN */
        if (mt_poll(d, MT_CONN_ON_LPCTL, BIT(2), BIT(2), 50))
            return 0;
    }
    brcm_log("mt: fw own failed\n");
    return -1;
}

int mt_drv_own(struct mt_dev *d)
{
    int i;

    for (i = 0; i < 10; i++) {
        mt_wr(d, MT_CONN_ON_LPCTL, BIT(1));     /* PCIE_LPCR_HOST_CLR_OWN */
        if (mt_poll(d, MT_CONN_ON_LPCTL, BIT(2), 0, 50))
            return 0;
    }
    brcm_log("mt: drv own failed\n");
    return -1;
}

/* ---------------- init / capability ---------------- */

int mt_mcu_get_nic_cap(struct mt_dev *d)
{
    struct {
        u8 rsv[4];
        u16 tag;
        u16 len;
    } __packed req = { .tag = 3, .len = 4 };
    int ret;
    u32 i, n;
    u8 *p;

    if (d->mcu_rsp_cap < 2048) {
        free(d->mcu_rsp);
        d->mcu_rsp = malloc(2048);
        d->mcu_rsp_cap = 2048;
    }
    ret = mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_CHIP_CONFIG), &req, sizeof(req), true);
    if (ret) {
        brcm_log("mt: nic cap cmd failed %d\n", ret);
        return ret;
    }
    if (d->mcu_rsp_len < 4) {
        brcm_log("mt: nic cap empty rsp len=%u\n", (unsigned)d->mcu_rsp_len);
        return -1;
    }
    p = d->mcu_rsp;
    n = p[0] | (p[1] << 8);
    brcm_log("mt: nic cap elements=%u rsp_len=%u\n", (unsigned)n,
             (unsigned)d->mcu_rsp_len);
    i = 4;
    while (n-- && i + 4 <= d->mcu_rsp_len) {
        u16 tag = p[i] | (p[i + 1] << 8);
        u16 tlen = p[i + 2] | (p[i + 3] << 8);
        const u8 *data = p + i + 4;
        if (tlen > d->mcu_rsp_len - i)
            break;
        if (tlen >= 4) {
            u32 dl = tlen - 4;
            if (tag == 0x07 && dl >= 6) {           /* MAC_ADDR */
                memcpy(d->mac, data, 6);
            } else if (tag == 0x08 && dl >= 13) {   /* PHY */
                u8 nss = data[4];
                u8 hw_path = data[10];
                d->antenna_mask = (u8)((1u << nss) - 1u);
                d->has_2g = (hw_path & 1) != 0;
                d->has_5g = (hw_path & 2) != 0;
            } else if (tag == 0x20 && dl >= 8) {    /* CHIP_CAP */
                d->chip_cap = (u64)rd32p(data) |
                              ((u64)rd32p(data + 4) << 32);
            } else if (tag == 0x22 && dl >= 6) {    /* EML_CAP */
                d->eml_cap = data[4] | (data[5] << 8);
            }
        }
        i += tlen;
    }
    brcm_log("mt: mac %02x:%02x:%02x:%02x:%02x:%02x ant=%x 2g=%d 5g=%d cap=%llx\n",
             d->mac[0], d->mac[1], d->mac[2], d->mac[3], d->mac[4], d->mac[5],
             (unsigned)d->antenna_mask, d->has_2g ? 1 : 0, d->has_5g ? 1 : 0,
             (unsigned long long)d->chip_cap);
    return 0;
}

int mt_mcu_set_eeprom(struct mt_dev *d)
{
    struct {
        u8 rsv[4];
        u16 tag;
        u16 len;
        u8 buffer_mode;
        u8 format;
        u16 buf_len;
    } __packed req = {
        .tag = 2,               /* UNI_EFUSE_BUFFER_MODE */
        .len = 8,
        .buffer_mode = 0,       /* EE_MODE_EFUSE */
        .format = 1,            /* EE_FORMAT_WHOLE */
        .buf_len = 0,
    };
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_EFUSE_CTRL), &req, sizeof(req), true);
}

int mt_mcu_fw_log_2_host(struct mt_dev *d, u8 ctrl)
{
    struct {
        u8 rsv[4];
        u16 tag;
        u16 len;
        u8 ctrl;
        u8 interval;
        u8 rsv2[2];
    } __packed req = {
        .tag = 0,               /* UNI_WSYS_CONFIG_FW_LOG_CTRL */
        .len = 8,
        .ctrl = ctrl,
    };
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_WSYS_CONFIG), &req, sizeof(req), true);
}

/* legacy NIC_POWER_CTRL restart */
static int mcu_restart(struct mt_dev *d)
{
    struct {
        u8 power_mode;
        u8 rsv[3];
    } __packed req = { .power_mode = 1 };
    return mt_mcu_send(d, MCU_CMD(MCU_CMD_NIC_POWER_CTRL), &req, sizeof(req), false);
}

int mt_mcu_init_hw(struct mt_dev *d)
{
    int ret;

    ret = mt_fw_own(d);
    if (ret)
        return ret;
    ret = mt_drv_own(d);
    if (ret)
        return ret;
    mt_rmw(d, MT_PCIE_MAC_PM, BIT(8), BIT(8));   /* L0S_DIS */

    mcu_restart(d);
    if (!mt_poll(d, MT_CONN_ON_MISC, 0x7, 0x1, 1000))
        brcm_log("mt: MCU not ready for fw download\n");

    ret = mt_fw_load_and_download(d);
    if (ret) {
        brcm_log("mt: fw download failed %d\n", ret);
        return ret;
    }
    ret = mt_mcu_get_nic_cap(d);
    if (ret)
        return ret;
    ret = mt_mcu_set_eeprom(d);
    if (ret) {
        brcm_log("mt: set eeprom failed %d\n", ret);
        return ret;
    }
    return 0;
}

/* ---------------- runtime configuration commands ---------------- */

int mt_mcu_set_channel_domain(struct mt_dev *d)
{
    static const u8 ch24[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
    static const u8 ch5[] = { 36, 40, 44, 48, 149, 153, 157, 161, 165 };
    u8 buf[8 + 8 + (sizeof(ch24) + sizeof(ch5)) * 8];
    u32 n24 = sizeof(ch24), n5 = sizeof(ch5);
    u32 i, off = 0, n = 0;
    u32 nch = n24 + n5;
    u32 nchlen = 8 + nch * 8;

    memset(buf, 0, sizeof(buf));
    memcpy(buf, "00", 2);
    buf[4] = 0;         /* bw_2g */
    buf[5] = 3;         /* bw_5g: 20_40_80_160 */
    buf[6] = 3;         /* bw_6g */
    off = 8;
    buf[off + 0] = 2;   /* tlv tag n_chan */
    buf[off + 2] = (u8)nchlen;
    buf[off + 3] = (u8)(nchlen >> 8);
    buf[off + 4] = (u8)n24;
    buf[off + 5] = (u8)n5;
    off += 8;
    for (i = 0; i < n24; i++, n++) {
        buf[off] = ch24[i];
        buf[off + 1] = 0;
        buf[off + 4] = 0; buf[off + 5] = 0; buf[off + 6] = 0; buf[off + 7] = 0;
        off += 8;
    }
    for (i = 0; i < n5; i++, n++) {
        buf[off] = ch5[i];
        buf[off + 1] = 0;
        buf[off + 4] = 0; buf[off + 5] = 0; buf[off + 6] = 0; buf[off + 7] = 0;
        off += 8;
    }
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_SET_DOMAIN_INFO), buf, off, true);
}

int mt_mcu_set_rts_thresh(struct mt_dev *d, u32 val)
{
    struct {
        u8 band_idx;
        u8 rsv[3];
        u16 tag;
        u16 len;
        u32 len_thresh;
        u32 pkt_thresh;
    } __packed req = {
        .band_idx = 0,
        .tag = 8,               /* UNI_BAND_CONFIG_RTS_THRESHOLD */
        .len = 12,
        .len_thresh = val,
        .pkt_thresh = 2,
    };
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_BAND_CONFIG), &req, sizeof(req), true);
}

int mt_mcu_set_rxfilter(struct mt_dev *d, u32 fif, u8 bit_op, u32 bit_map)
{
    struct {
        u8 band_idx;
        u8 rsv1[3];
        u16 tag;
        u16 len;
        u8 mode;
        u8 rsv2[3];
        u32 fif;
        u32 bit_map;
        u8 bit_op;
        u8 pad[51];
    } __packed req;
    memset(&req, 0, sizeof(req));
    req.band_idx = 0;
    req.tag = 0x0c;             /* UNI_BAND_CONFIG_SET_MAC80211_RX_FILTER */
    req.len = sizeof(req) - 4;
    req.mode = fif ? 0 : 1;
    req.fif = fif;
    req.bit_map = bit_map;
    req.bit_op = bit_op;
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_BAND_CONFIG), &req, sizeof(req), true);
}

/* ---------------- TLV message builder ---------------- */

struct mt_msg {
    u8 *buf;
    u32 cap;
    u32 len;
};

static void msg_init(struct mt_msg *m, u8 *buf, u32 cap, u32 hdrlen)
{
    m->buf = buf;
    m->cap = cap;
    m->len = hdrlen;
    memset(buf, 0, cap);
}

static u8 *msg_tlv(struct mt_msg *m, u16 tag, u16 len)
{
    struct { u16 tag, len; } __packed *t;
    u16 ntlv;

    if (m->len + len > m->cap || len < 4)
        return NULL;
    t = (void *)(m->buf + m->len);
    memset(t, 0, len);
    t->tag = tag;
    t->len = len;
    ntlv = m->buf[2] | (m->buf[3] << 8);
    ntlv++;
    m->buf[2] = (u8)ntlv;
    m->buf[3] = (u8)(ntlv >> 8);
    m->len += len;
    return (u8 *)t;
}

/* BSS / STA TLV ids */
#define UNI_BSS_INFO_BASIC     0
#define UNI_BSS_INFO_RLM       2
#define UNI_BSS_INFO_BSS_COLOR 4
#define UNI_BSS_INFO_HE_BASIC  5
#define UNI_BSS_INFO_11V_MBSSID 6
#define UNI_BSS_INFO_RATE      11
#define UNI_BSS_INFO_QBSS      15
#define UNI_BSS_INFO_SEC       16
#define UNI_BSS_INFO_PS        21
#define UNI_BSS_INFO_BCNFT     22
#define UNI_BSS_INFO_IFS_TIME  23
#define UNI_BSS_INFO_PM_DISABLE 27
#define UNI_BSS_INFO_MLD       26
#define UNI_BSS_INFO_EHT       30

#define STA_REC_BASIC          0
#define STA_REC_RA             1
#define STA_REC_STATE          7
#define STA_REC_HT             9
#define STA_REC_VHT            10
#define STA_REC_HW_AMSDU       15
#define STA_REC_PHY            0x15
#define STA_REC_HE_V2          0x19
#define STA_REC_MLD            0x20
#define STA_REC_MLD_OFF        0x23
#define STA_REC_REMOVE         0x25
#define STA_REC_KEY_V3         0x27
#define STA_REC_HDR_TRANS      0x2b

#define CMD_CBW_20MHZ          0
#define CMD_CBW_40MHZ          1
#define CMD_CBW_80MHZ          2
#define CMD_CBW_160MHZ         3

#define CONNECTION_INFRA_STA   (1u | (1u << 16))
#define CONNECTION_INFRA_AP    (2u | (1u << 16))

static void put_le16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void put_le32(u8 *p, u32 v)
{
    p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24);
}

int mt_mcu_dev_add(struct mt_dev *d)
{
    u8 buf[64];
    int ret;

    /* DEV_INFO_UPDATE: active device */
    memset(buf, 0, sizeof(buf));
    buf[0] = (u8)d->omac_idx;
    buf[1] = d->band_idx;
    put_le16(buf + 4, 0);          /* DEV_INFO_ACTIVE tag */
    put_le16(buf + 6, 12);
    buf[8] = 1;                    /* active */
    buf[9] = 0;                    /* link_idx */
    memcpy(buf + 10, d->mac, 6);
    ret = mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_DEV_INFO_UPDATE), buf, 16, true);
    if (ret) {
        brcm_log("mt: dev info add failed %d\n", ret);
        return ret;
    }

    /* BSS basic (inactive connection state) */
    memset(buf, 0, sizeof(buf));
    buf[0] = (u8)d->bss_idx;
    put_le16(buf + 4, UNI_BSS_INFO_BASIC);
    put_le16(buf + 6, 32);
    buf[8] = 1;                    /* active */
    buf[9] = (u8)d->omac_idx;
    buf[10] = 0;                   /* hw_bss_idx */
    buf[11] = d->band_idx;
    put_le32(buf + 12, CONNECTION_INFRA_STA);
    buf[16] = 1;                   /* conn_state */
    buf[17] = (u8)d->wmm_idx;
    put_le16(buf + 24, d->bss_wcid);
    put_le16(buf + 30, d->bss_wcid);
    ret = mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_BSS_INFO_UPDATE), buf, 4 + 32, true);
    if (ret)
        brcm_log("mt: bss basic add failed %d\n", ret);
    return ret;
}

/* Message 1: RLM (channel context) */
int mt_mcu_set_chctx(struct mt_dev *d)
{
    u8 buf[64];
    struct mt_msg m;
    u8 *t;
    struct mt_ap_info *ap = &d->cur_ap;
    u8 streams = 0, i, band;
    u8 sco = 0;

    band = ap->band ? 2 : 1;
    for (i = 0; i < 8; i++)
        if (d->antenna_mask & (1u << i))
            streams++;
    if (streams == 0)
        streams = 2;
    if (ap->channel < ap->center_chan)
        sco = 1;
    else if (ap->channel > ap->center_chan)
        sco = 3;

    msg_init(&m, buf, sizeof(buf), 4);
    m.buf[0] = (u8)d->bss_idx;
    t = msg_tlv(&m, UNI_BSS_INFO_RLM, 16);
    if (!t)
        return -1;
    t[4] = ap->channel;
    t[5] = ap->center_chan ? ap->center_chan : ap->channel;
    t[6] = 0;
    t[7] = ap->bw;
    t[8] = streams;
    t[9] = streams;
    t[10] = ap->bw == CMD_CBW_20MHZ ? 0 : 4;
    t[11] = sco;
    t[12] = band;
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_BSS_INFO_UPDATE), m.buf, m.len, true);
}

int mt_mcu_bss_info(struct mt_dev *d, bool enable)
{
    u8 buf[512];
    struct mt_msg m;
    u8 *t;
    struct mt_ap_info *ap = &d->cur_ap;
    u8 streams = 0, i, band, phymode, idx;
    u8 sco = 0;
    u16 nonht;

    band = ap->band ? 2 : 1;
    for (i = 0; i < 8; i++)
        if (d->antenna_mask & (1u << i))
            streams++;
    if (streams == 0)
        streams = 2;
    if (ap->channel < ap->center_chan)
        sco = 1;
    else if (ap->channel > ap->center_chan)
        sco = 3;
    if (ap->band) {
        phymode = 0x01 | (ap->ht_supported ? 0x10 : 0) |
                  (ap->vht_supported ? 0x20 : 0);
        nonht = 3;
        idx = 18;
    } else {
        phymode = 0x06 | (ap->ht_supported ? 0x08 : 0);
        nonht = 1;
        idx = 14;
    }

    msg_init(&m, buf, sizeof(buf), 4);
    m.buf[0] = (u8)d->bss_idx;

    /* basic */
    t = msg_tlv(&m, UNI_BSS_INFO_BASIC, 32);
    if (!t) return -1;
    t[4] = 1;                       /* active */
    t[5] = (u8)d->omac_idx;
    t[6] = 0;                       /* hw_bss_idx */
    t[7] = d->band_idx;
    put_le32(t + 8, CONNECTION_INFRA_STA);
    t[12] = enable ? 0 : 1;         /* conn_state = !enable */
    t[13] = (u8)d->wmm_idx;
    memcpy(t + 14, ap->bssid, 6);
    put_le16(t + 20, d->bss_wcid);
    put_le16(t + 22, ap->bi ? ap->bi : 100);
    t[24] = ap->dtim_period ? ap->dtim_period : 1;
    t[25] = phymode;
    put_le16(t + 26, d->sta_wcid);
    put_le16(t + 28, nonht);
    t[30] = 0;                      /* phymode_ext */
    t[31] = (u8)d->bss_idx;

    /* sec */
    t = msg_tlv(&m, UNI_BSS_INFO_SEC, 8);
    if (!t) return -1;
    if (d->cipher_set) {
        t[4] = 7;                   /* MODE_WPA2_PSK */
        t[5] = 6;
        t[6] = 4;                   /* CONNAC3_CIPHER_AES_CCMP */
    } else {
        t[4] = 0;                   /* MODE_OPEN */
        t[5] = 1;
        t[6] = 0;
    }

    /* rate */
    t = msg_tlv(&m, UNI_BSS_INFO_RATE, 16);
    if (!t) return -1;
    put_le16(t + 6, ap->band ? 0x0540 : 0x000f);
    t[12] = ap->band ? 0 : 1;       /* short_preamble */
    t[13] = idx;
    t[14] = idx;

    /* qos */
    t = msg_tlv(&m, UNI_BSS_INFO_QBSS, 8);
    if (!t) return -1;
    t[4] = 1;

    /* mld */
    t = msg_tlv(&m, UNI_BSS_INFO_MLD, 20);
    if (!t) return -1;
    t[4] = 0xff;                    /* group_mld_id */
    t[5] = (u8)(d->bss_idx + 32);   /* own_mld_id */
    memcpy(t + 6, d->mac, 6);
    t[12] = 0xff;                   /* remap_idx */
    t[13] = 0xff;                   /* link_id */
    t[14] = 0;

    /* ifs time */
    t = msg_tlv(&m, UNI_BSS_INFO_IFS_TIME, 20);
    if (!t) return -1;
    t[4] = 1;                       /* slot_valid */
    put_le16(t + 8, 9);

    if (enable) {
        /* rlm */
        t = msg_tlv(&m, UNI_BSS_INFO_RLM, 16);
        if (!t) return -1;
        t[4] = ap->channel;
        t[5] = ap->center_chan ? ap->center_chan : ap->channel;
        t[6] = 0;
        t[7] = ap->bw;
        t[8] = streams;
        t[9] = streams;
        t[10] = ap->bw == CMD_CBW_20MHZ ? 0 : 4;
        t[11] = sco;
        t[12] = band;
        /* mbssid */
        t = msg_tlv(&m, UNI_BSS_INFO_11V_MBSSID, 8);
        if (!t) return -1;
    }

    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_BSS_INFO_UPDATE), m.buf, m.len, true);
}

/* ---------------- STA record update ---------------- */

static u32 legacy_rates_field(struct mt_dev *d)
{
    u16 supp = d->cur_ap.supp_rates;
    if (d->cur_ap.band)
        return ((u32)(supp & 0xff)) << 6;
    return (((u32)(supp >> 4) & 0xff) << 6) | (supp & 0xf);
}

int mt_mcu_sta_add(struct mt_dev *d, bool assoc)
{
    u8 buf[512];
    struct mt_msg m;
    u8 *t;
    struct mt_ap_info *ap = &d->cur_ap;
    u8 phy_type;
    u8 af, mm, wcid = (u8)d->sta_wcid;
    u16 capab;

    msg_init(&m, buf, sizeof(buf), 8);
    m.buf[0] = (u8)d->bss_idx;
    m.buf[1] = wcid;
    m.buf[4] = 1;                   /* is_tlv_append */
    m.buf[5] = (u8)d->omac_idx;     /* muar_idx */

    /* STA_REC_BASIC */
    t = msg_tlv(&m, STA_REC_BASIC, 20);
    if (!t) return -1;
    put_le32(t + 4, CONNECTION_INFRA_AP);
    t[8] = 2;                       /* CONN_STATE_PORT_SECURE */
    t[9] = 1;                       /* qos */
    put_le16(t + 10, d->aid);
    memcpy(t + 12, ap->bssid, 6);
    put_le16(t + 18, assoc ? 1 : 3);

    /* STA_REC_PHY */
    if (ap->band)
        phy_type = 0x08 | (ap->ht_supported ? 0x10 : 0) |
                   (ap->vht_supported ? 0x20 : 0);
    else
        phy_type = 0x03 | (ap->ht_supported ? 0x10 : 0);

    af = ap->ht_supported ? ap->ht_ampdu_factor : 0;
    mm = ap->ht_supported ? ap->ht_ampdu_density : 0;
    t = msg_tlv(&m, STA_REC_PHY, 12);
    if (!t) return -1;
    put_le16(t + 4, ap->basic_rates);
    t[6] = phy_type;
    t[7] = (u8)(((mm & 0x7) << 2) | (af & 0x3));
    t[8] = 0;
    t[9] = (u8)(2 * ap->rssi + 220);
    t[10] = af;

    if (ap->ht_supported) {
        t = msg_tlv(&m, STA_REC_HT, 8);
        if (!t) return -1;
        put_le16(t + 4, ap->ht_cap);
    }
    if (ap->vht_supported) {
        t = msg_tlv(&m, STA_REC_VHT, 16);
        if (!t) return -1;
        put_le32(t + 4, ap->vht_cap);
        put_le16(t + 8, ap->vht_rx_mcs_map);
        put_le16(t + 10, ap->vht_tx_mcs_map);
    }

    /* STA_REC_RA */
    t = msg_tlv(&m, STA_REC_RA, 16);
    if (!t) return -1;
    put_le16(t + 4, (u16)legacy_rates_field(d));
    if (ap->ht_supported)
        memcpy(t + 6, ap->ht_mcs, 10);

    /* STA_REC_STATE (v2) */
    t = msg_tlv(&m, STA_REC_STATE, 16);
    if (!t) return -1;
    t[4] = assoc ? 2 : 0;           /* MT76_STA_INFO_STATE_ASSOC/NONE */
    if (ap->vht_supported)
        t[12] = ap->bw;             /* vht_opmode bandwidth */

    if (assoc) {
        /* STA_REC_MLD */
        t = msg_tlv(&m, STA_REC_MLD, 28);
        if (!t) return -1;
        memcpy(t + 4, ap->bssid, 6);
        put_le16(t + 10, d->sta_wcid);  /* primary_id */
        put_le16(t + 12, 0);            /* secondary_id */
        put_le16(t + 14, d->sta_wcid);  /* wlan_id */
        t[16] = 1;                      /* link_num */
        put_le16(t + 20, d->sta_wcid);  /* link[0].wlan_id */
        t[22] = (u8)d->bss_idx;
    }

    /* STA_REC_HDR_TRANS */
    t = msg_tlv(&m, STA_REC_HDR_TRANS, 8);
    if (!t) return -1;
    t[4] = 0;                       /* from_ds */
    t[5] = 1;                       /* to_ds */
    t[6] = 0;                       /* dis_rx_hdr_tran: HW decap on */
    t[7] = 0;

    capab = 0;
    (void)capab;
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_STA_REC_UPDATE), m.buf, m.len, true);
}

int mt_mcu_sta_remove(struct mt_dev *d)
{
    u8 buf[64];
    struct mt_msg m;
    u8 *t;

    msg_init(&m, buf, sizeof(buf), 8);
    m.buf[0] = (u8)d->bss_idx;
    m.buf[1] = (u8)d->sta_wcid;
    m.buf[4] = 1;
    m.buf[5] = (u8)d->omac_idx;
    t = msg_tlv(&m, STA_REC_REMOVE, 8);
    if (!t) return -1;
    t[4] = 0;
    t = msg_tlv(&m, STA_REC_MLD_OFF, 4);
    if (!t) return -1;
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_STA_REC_UPDATE), m.buf, m.len, true);
}

int mt_mcu_sta_key(struct mt_dev *d, bool add, u8 key_id, const u8 *key,
                   u16 key_len, bool pairwise)
{
    u8 buf[128];
    struct mt_msg m;
    u8 *t;
    u16 widx = pairwise ? d->sta_wcid : d->bss_wcid;
    u8 muar = pairwise ? (u8)d->omac_idx : 0x0e;

    msg_init(&m, buf, sizeof(buf), 8);
    m.buf[0] = (u8)d->bss_idx;
    m.buf[1] = (u8)(widx & 0xff);
    m.buf[4] = 1;
    m.buf[5] = muar;
    m.buf[6] = (u8)((widx >> 8) & 0x7);

    t = msg_tlv(&m, STA_REC_KEY_V3, 68);
    if (!t) return -1;
    t[4] = add ? 1 : 0;             /* add */
    if (pairwise) {
        t[5] = 1;                   /* tx_key */
        t[6] = 1;                   /* key_type */
    }
    t[7] = 0;                       /* is_authenticator */
    memcpy(t + 8, d->cur_ap.bssid, 6);
    t[14] = (u8)d->bss_idx;
    t[15] = 4;                      /* CIPHER_AES_CCMP */
    t[16] = key_id;
    t[17] = (u8)key_len;
    t[18] = (u8)widx;
    t[19] = 1;                      /* mgmt_prot */
    if (key && key_len <= 32)
        memcpy(t + 20, key, key_len);
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_STA_REC_UPDATE), m.buf, m.len, true);
}

/* ---------------- scan / power save ---------------- */

int mt_mcu_hw_scan_ssid(struct mt_dev *d, const char *ssid)
{
    static u8 buf[1024];
    static const u8 ch24[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
    static const u8 ch5[] = { 36, 40, 44, 48, 149, 153, 157, 161, 165 };
    struct mt_msg m;
    u8 *t;
    u32 i, n;

    msg_init(&m, buf, sizeof(buf), 4);
    buf[0] = 0x81;                  /* scan seq | band<<7 */
    buf[1] = (u8)d->bss_idx;

    t = msg_tlv(&m, 1, 20);         /* UNI_SCAN_REQ */
    if (!t) return -1;
    t[4] = 1;                       /* active */
    t[5] = 2;                       /* probe_req_num */
    t[6] = 0x20;                    /* SCAN_FUNC_SPLIT_SCAN */
    t[7] = 0;

    t = msg_tlv(&m, 10, 368);       /* UNI_SCAN_SSID */
    if (!t) return -1;
    if (ssid && ssid[0]) {
        u32 sl = strlen(ssid);
        if (sl > 32) sl = 32;
        t[4] = 1 << 2;              /* specified + wildcard */
        t[5] = 1;                   /* ssids_num */
        t[8] = (u8)sl;
        memcpy(t + 12, ssid, sl);
    } else {
        t[4] = 1;                   /* wildcard SSID */
        t[5] = 0;                   /* ssids_num */
    }

    t = msg_tlv(&m, 11, 16);        /* UNI_SCAN_BSSID */
    if (!t) return -1;

    t = msg_tlv(&m, 12, 136);       /* UNI_SCAN_CHANNEL */
    if (!t) return -1;
    t[4] = 4;                       /* specified channels */
    t[5] = (u8)(sizeof(ch24) + sizeof(ch5));
    n = 0;
    for (i = 0; i < sizeof(ch24); i++, n++) {
        t[8 + n * 2] = 1;
        t[8 + n * 2 + 1] = ch24[i];
    }
    for (i = 0; i < sizeof(ch5); i++, n++) {
        t[8 + n * 2] = 2;
        t[8 + n * 2 + 1] = ch5[i];
    }

    t = msg_tlv(&m, 14, 12);        /* UNI_SCAN_MISC */
    if (!t) return -1;

    {
        static const u8 r24[] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
        static const u8 rext[] = { 0x30, 0x48, 0x60, 0x6c };
        static const u8 r5[] = { 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };
        u8 iebuf[64];
        u32 ilen;

        /* 2.4G probe IEs: SSID wildcard + rates */
        ilen = 0;
        iebuf[ilen++] = 0; iebuf[ilen++] = 0;
        iebuf[ilen++] = 1; iebuf[ilen++] = 8; memcpy(iebuf + ilen, r24, 8); ilen += 8;
        iebuf[ilen++] = 50; iebuf[ilen++] = 4; memcpy(iebuf + ilen, rext, 4); ilen += 4;
        t = msg_tlv(&m, 13, (u16)(8 + ilen));
        if (!t) return -1;
        t[4] = (u8)ilen; t[5] = (u8)(ilen >> 8);
        t[6] = 1;
        memcpy(t + 8, iebuf, ilen);

        /* 5G probe IEs: SSID wildcard + rates */
        ilen = 0;
        iebuf[ilen++] = 0; iebuf[ilen++] = 0;
        iebuf[ilen++] = 1; iebuf[ilen++] = 8; memcpy(iebuf + ilen, r5, 8); ilen += 8;
        t = msg_tlv(&m, 13, (u16)(8 + ilen));
        if (!t) return -1;
        t[4] = (u8)ilen; t[5] = (u8)(ilen >> 8);
        t[6] = 2;
        memcpy(t + 8, iebuf, ilen);
    }

    d->scan_done = false;
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_SCAN_REQ), m.buf, m.len, true);
}

int mt_mcu_hw_scan(struct mt_dev *d)
{
    return mt_mcu_hw_scan_ssid(d, NULL);
}

int mt_mcu_roc_acquire(struct mt_dev *d, u32 max_ms)
{
    u8 buf[32];
    struct mt_ap_info *ap = &d->cur_ap;
    int ret, waited;

    memset(buf, 0, sizeof(buf));
    /* header: 4 zero bytes, then roc_acquire_tlv (tag=0) */
    buf[4] = 0; buf[5] = 0;         /* tag */
    buf[6] = 24; buf[7] = 0;        /* len */
    buf[8] = (u8)d->bss_idx;        /* bss_idx */
    buf[9] = ++d->roc_token;        /* tokenid */
    buf[10] = ap->channel;          /* control_channel */
    buf[11] = 0;                    /* sco: 20MHz primary */
    buf[12] = ap->band ? 2 : 1;     /* band */
    buf[13] = 0;                    /* bw: 20MHz */
    buf[14] = ap->channel;          /* center_chan */
    buf[15] = 0;                    /* center_chan2 */
    buf[16] = 0;                    /* bw_from_ap */
    buf[17] = ap->channel;          /* center_chan_from_ap */
    buf[18] = 0;
    buf[19] = 0;                    /* reqtype JOIN */
    put_le32(buf + 20, max_ms);
    buf[24] = 0xff;                 /* dbdcband auto */

    d->roc_grant = false;
    ret = mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_ROC), buf, 28, true);
    if (ret) {
        brcm_log("mt: roc acquire cmd ret=%d\n", ret);
        return ret;
    }
    for (waited = 0; waited < 1000; waited += 2) {
        mt_rx_reap(d, &d->rx_mcu, 32, mcu_rx_cb);
        if (d->roc_grant)
            return 0;
        usleep(2000);
    }
    brcm_log("mt: roc grant timeout\n");
    return -1;
}

int mt_mcu_roc_abort(struct mt_dev *d)
{
    u8 buf[32];
    memset(buf, 0, sizeof(buf));
    buf[4] = 1; buf[5] = 0;         /* tag UNI_ROC_ABORT */
    buf[6] = 12; buf[7] = 0;        /* len */
    buf[8] = (u8)d->bss_idx;
    buf[9] = d->roc_token;
    buf[10] = 0xff;                 /* dbdcband auto */
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_ROC), buf, 20, true);
}

int mt_mcu_set_rx_ps(struct mt_dev *d, u8 ps_state)
{
    u8 buf[32];
    struct mt_msg m;
    u8 *t;

    msg_init(&m, buf, sizeof(buf), 4);
    buf[0] = (u8)d->bss_idx;
    t = msg_tlv(&m, UNI_BSS_INFO_PS, 8);
    if (!t) return -1;
    t[4] = ps_state;
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_BSS_INFO_UPDATE), m.buf, m.len, true);
}

int mt_mcu_set_deep_sleep(struct mt_dev *d, bool enable)
{
    u8 buf[336];
    const char *s = enable ? "KeepFullPwr 0" : "KeepFullPwr 1";
    u16 clen = (u16)(strlen(s) + 1);

    memset(buf, 0, sizeof(buf));
    put_le16(buf + 4, 0x02);        /* UNI_CHIP_CONFIG_CHIP_CFG */
    put_le16(buf + 6, (u16)(sizeof(buf) - 4));
    put_le16(buf + 12, clen);       /* config.data_size */
    memcpy(buf + 16, s, clen);
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_CHIP_CONFIG), buf, sizeof(buf), false);
}

int mt_mcu_bss_pm_disable(struct mt_dev *d)
{
    u8 buf[16];
    struct mt_msg m;

    msg_init(&m, buf, sizeof(buf), 4);
    buf[0] = (u8)d->bss_idx;
    if (!msg_tlv(&m, UNI_BSS_INFO_PM_DISABLE, 4))
        return -1;
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_BSS_INFO_UPDATE), m.buf, m.len, true);
}

int mt_mcu_bss_bcnft(struct mt_dev *d)
{
    u8 buf[32];
    struct mt_msg m;
    u8 *t;
    struct mt_ap_info *ap = &d->cur_ap;

    msg_init(&m, buf, sizeof(buf), 4);
    buf[0] = (u8)d->bss_idx;
    t = msg_tlv(&m, UNI_BSS_INFO_BCNFT, 12);
    if (!t) return -1;
    put_le16(t + 4, ap->bi ? ap->bi : 100);
    t[6] = ap->dtim_period ? ap->dtim_period : 1;
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_BSS_INFO_UPDATE), m.buf, m.len, true);
}

int mt_mcu_set_tx(struct mt_dev *d)
{
    u8 buf[128];
    struct mt_msg m;
    u8 *t;
    int ac;

    msg_init(&m, buf, sizeof(buf), 4);
    buf[0] = (u8)d->bss_idx;
    for (ac = 0; ac < 4; ac++) {
        t = msg_tlv(&m, 0, 12);     /* MCU_EDCA_AC_PARAM */
        if (!t) return -1;
        t[4] = (u8)ac;              /* queue */
        t[5] = 0x0f;                /* set all */
        t[6] = 5;                   /* cw_min fls */
        t[7] = 10;                  /* cw_max fls */
        put_le16(t + 8, 0);         /* txop */
        t[10] = 2;                  /* aifs */
    }
    return mt_mcu_send_uni(d, MCU_UNI_CMD(CMD_EDCA_UPDATE), m.buf, m.len, true);
}
