/* MT7925 MLME: scan result parsing, association and WPA2-PSK/CCMP 4-way. */
#include "mt7925.h"
#include "utils/log.h"
#include "utils/aes.h"
#include "utils/pbkdf2.h"

#include <string.h>
#include <unistd.h>

#define FC_MGMT_ASSOC_REQ   0x0000
#define FC_MGMT_ASSOC_RESP  0x0010
#define FC_MGMT_PROBE_RESP  0x0050
#define FC_MGMT_BEACON      0x0080
#define FC_MGMT_DISASSOC    0x00a0
#define FC_MGMT_AUTH        0x00b0
#define FC_MGMT_DEAUTH      0x00c0

#define ETH_P_EAPOL         0x888e

#define KI_VER_MSK          0x0007
#define KI_PAIRWISE         0x0008
#define KI_INSTALL          0x0040
#define KI_ACK              0x0080
#define KI_MIC              0x0100
#define KI_SECURE           0x0200
#define KI_ENCRYPTED        0x1000

static void log_hex(const char *tag, const u8 *p, u32 n)
{
    char line[3 + 32 * 2 + 1];
    u32 i;
    if (n > 32)
        n = 32;
    for (i = 0; i < n; i++) {
        static const char hx[] = "0123456789abcdef";
        line[i * 2] = hx[p[i] >> 4];
        line[i * 2 + 1] = hx[p[i] & 15];
    }
    line[n * 2] = 0;
    brcm_log("mt: %s=%s\n", tag, line);
}

static void poll_all(struct mt_dev *d)
{
    mt_mcu_poll_events(d);
    mt_data_poll(d);
}

static s8 rate_pos(u8 r)
{
    switch (r & 0x7f) {
    case 2: return 0;
    case 4: return 1;
    case 11: return 2;
    case 22: return 3;
    case 12: return 4;
    case 18: return 5;
    case 24: return 6;
    case 36: return 7;
    case 48: return 8;
    case 72: return 9;
    case 96: return 10;
    case 108: return 11;
    default: return -1;
    }
}

static void scan_apply_rates(struct mt_ap_info *ap, const u8 *raw, u32 n)
{
    u32 i;
    bool band5 = ap->channel > 14;

    ap->supp_rates = 0;
    ap->basic_rates = 0;
    for (i = 0; i < n; i++) {
        s8 pos = rate_pos(raw[i]);
        u8 bit;
        if (pos < 0)
            continue;
        if (band5) {
            if (pos < 4)
                continue;
            bit = (u8)(pos - 4);
        } else {
            bit = (u8)pos;
        }
        ap->supp_rates |= (u16)(1u << bit);
        if (raw[i] & 0x80)
            ap->basic_rates |= (u16)(1u << bit);
    }
    if (!ap->basic_rates)
        ap->basic_rates = band5 ? 0x0015 : 0x000f;
}

static void scan_parse_rsn(struct mt_ap_info *ap, const u8 *raw, u32 ielen)
{
    const u8 *d = raw + 2;      /* skip EID/len */
    const u8 *end = raw + 2 + ielen;
    const u8 *p;
    u16 n;
    u32 i;

    if (ielen < 8)
        return;
    p = d + 2;                  /* version */
    if (p + 4 > end)
        return;
    p += 4;                     /* group cipher */
    if (p + 2 > end)
        return;
    n = get_unaligned_le16(p);
    p += 2;
    if (n == 0 || p + 4 * n > end)
        return;
    ap->has_rsn = true;
    for (i = 0; i < n; i++) {
        if (p[i * 4 + 3] == 4)  /* CCMP */
            ap->rsn_pairwise = 4;
    }
    p += 4 * n;
    if (p + 2 > end)
        return;
    n = get_unaligned_le16(p);
    p += 2;
    if (n == 0 || p + 4 * n > end)
        return;
    for (i = 0; i < n; i++) {
        u8 akm = p[i * 4 + 3];
        if (akm == 2) {         /* PSK */
            ap->rsn_akm = 2;
            break;
        }
        if (ap->rsn_akm == 0)
            ap->rsn_akm = akm;
    }
}

void mt_mlme_scan_result(struct mt_dev *d, const u8 *frame, u32 len, s8 rssi)
{
    struct mt_ap_info *ap = NULL;
    const u8 *bssid, *ie, *end;
    u16 fc;
    int i;
    bool vht_op = false;
    u8 vht_width = 0, vht_seg0 = 0, ht_primary = 0, ht_sec = 0;
    bool ht_op = false;
    u8 rates_raw[64];
    u32 rates_n = 0;

    if (len < 36)
        return;
    fc = get_unaligned_le16(frame);
    if ((fc & 0x000c) != 0)
        return;
    if ((fc & 0x00f0) != FC_MGMT_BEACON && (fc & 0x00f0) != FC_MGMT_PROBE_RESP)
        return;
    bssid = frame + 16;
    if (bssid[0] & 1)
        return;


    for (i = 0; i < d->n_aps; i++) {
        if (!memcmp(d->aps[i].bssid, bssid, 6)) {
            ap = &d->aps[i];
            break;
        }
    }
    if (!ap) {
        if (d->n_aps >= MT_MAX_APS)
            return;
        ap = &d->aps[d->n_aps++];
        memset(ap, 0, sizeof(*ap));
        memcpy(ap->bssid, bssid, 6);
    }
    if (rssi > ap->rssi || ap->rssi == 0)
        ap->rssi = rssi;
    ap->capab = get_unaligned_le16(frame + 34);
    ap->bi = get_unaligned_le16(frame + 32);
    ap->channel = 0;

    ie = frame + 36;
    end = frame + len;
    while (ie + 2 <= end && ie + 2 + ie[1] <= end) {
        u8 id = ie[0], ielen = ie[1];
        const u8 *data = ie + 2;
        switch (id) {
        case 0:                 /* SSID */
            if (ielen <= 32) {
                memcpy(ap->ssid, data, ielen);
                ap->ssid[ielen] = 0;
                ap->ssid_len = ielen;
            }
            break;
        case 1:                 /* supported rates */
            if (rates_n + ielen <= sizeof(rates_raw)) {
                memcpy(rates_raw + rates_n, data, ielen);
                rates_n += ielen;
            }
            break;
        case 3:                 /* DS params */
            if (ielen >= 1)
                ap->channel = data[0];
            break;
        case 5:                 /* TIM */
            if (ielen >= 2)
                ap->dtim_period = data[1];
            break;
        case 45:                /* HT capabilities */
            if (ielen >= 22) {
                ap->ht_supported = true;
                ap->ht_cap = get_unaligned_le16(data);
                ap->ht_ampdu_factor = data[2] & 3;
                ap->ht_ampdu_density = (data[2] >> 2) & 7;
                memcpy(ap->ht_mcs, data + 3, 10);
            }
            break;
        case 61:                /* HT operation */
            if (ielen >= 2) {
                ht_op = true;
                ht_primary = data[0];
                ht_sec = data[1];
                if (!ap->channel)
                    ap->channel = ht_primary;
            }
            break;
        case 48:                /* RSN */
            if (2 + ielen <= sizeof(ap->rsn_ie)) {
                memcpy(ap->rsn_ie, ie, 2 + ielen);
                ap->rsn_ie_len = (u8)(2 + ielen);
            }
            scan_parse_rsn(ap, ie, ielen);
            break;
        case 50:                /* extended supported rates */
            if (rates_n + ielen <= sizeof(rates_raw)) {
                memcpy(rates_raw + rates_n, data, ielen);
                rates_n += ielen;
            }
            break;
        case 191:               /* VHT capabilities */
            if (ielen >= 12) {
                ap->vht_supported = true;
                ap->vht_cap = get_unaligned_le32(data);
                ap->vht_rx_mcs_map = get_unaligned_le16(data + 4);
                ap->vht_tx_mcs_map = get_unaligned_le16(data + 8);
            }
            break;
        case 192:               /* VHT operation */
            if (ielen >= 5) {
                vht_op = true;
                vht_width = data[0];
                vht_seg0 = data[1];
            }
            break;
        default:
            break;
        }
        ie += 2 + ielen;
    }

    ap->band = ap->channel > 14 ? 1 : 0;
    if (ap->band && !ap->ht_supported)
        ap->vht_supported = false;      /* safety */
    if (vht_op && ap->band && ap->vht_supported) {
        if (vht_width == 1) {
            ap->bw = 2;                 /* 80 MHz */
            ap->center_chan = vht_seg0;
        } else if (vht_width == 2) {
            ap->bw = 3;                 /* 160 MHz */
            ap->center_chan = vht_seg0;
        } else if (ht_op && (ht_sec == 1 || ht_sec == 3)) {
            ap->bw = 1;
            ap->center_chan = (u8)(ap->channel + (ht_sec == 1 ? 2 : -2));
        } else {
            ap->bw = 0;
            ap->center_chan = ap->channel;
        }
    } else if (ht_op && ht_primary && ap->band && (ht_sec == 1 || ht_sec == 3)) {
        ap->bw = 1;
        ap->center_chan = (u8)(ap->channel + (ht_sec == 1 ? 2 : -2));
    } else {
        ap->bw = 0;
        ap->center_chan = ap->channel;
    }
    scan_apply_rates(ap, rates_raw, rates_n);
}

int mt_mlme_find_ap(struct mt_dev *d, const char *ssid)
{
    int i, best = -1;

    for (i = 0; i < d->n_aps; i++) {
        struct mt_ap_info *ap = &d->aps[i];
        if (!ap->ssid_len || strcmp((const char *)ap->ssid, ssid))
            continue;
        if (ap->has_rsn && (ap->rsn_akm != 2 || ap->rsn_pairwise != 4))
            continue;
        if (best < 0)
            best = i;
        else if (ap->band > d->aps[best].band)
            best = i;
        else if (ap->band == d->aps[best].band &&
                 ap->rssi > d->aps[best].rssi)
            best = i;
    }
    return best;
}

int mt_mlme_scan_start_ssid(struct mt_dev *d, const char *ssid)
{
    int ret, waited;

    if (d->state != MT_STATE_FW_LOADED)
        return -1;
    d->n_aps = 0;
    d->scan_done = false;
    d->state = MT_STATE_SCANNING;
    ret = mt_mcu_hw_scan_ssid(d, ssid);
    if (ret) {
        brcm_log("mt: hw scan cmd failed %d\n", ret);
        d->state = MT_STATE_FW_LOADED;
        return ret;
    }
    for (waited = 0; waited < 15000; waited += 2) {
        poll_all(d);
        if (d->scan_done)
            break;
        usleep(2000);
    }
    d->state = MT_STATE_FW_LOADED;
    if (!d->scan_done) {
        brcm_log("mt: scan timeout aps=%d\n", d->n_aps);
        return -2;
    }
    brcm_log("mt: scan done aps=%d\n", d->n_aps);
    return 0;
}

int mt_mlme_scan_start(struct mt_dev *d)
{
    return mt_mlme_scan_start_ssid(d, NULL);
}

/* ---------------- association frames ---------------- */

static int mgmt_send(struct mt_dev *d, u16 fc, const u8 *da,
                     const u8 *body, u32 bodylen)
{
    int r;
    u8 frame[512];
    u8 *p = frame;

    if (24 + bodylen > sizeof(frame))
        return -1;
    put_unaligned_le16(fc, p);
    put_unaligned_le16(0, p + 2);
    memcpy(p + 4, da, 6);
    memcpy(p + 10, d->mac, 6);
    memcpy(p + 16, d->cur_ap.bssid, 6);
    put_unaligned_le16((u16)((d->mgmt_seq++ & 0xfff) << 4), p + 22);
    memcpy(p + 24, body, bodylen);
    r = mt_data_tx_mgmt(d, frame, 24 + bodylen);
    brcm_log("mt: mgmt tx fc=%04x len=%u r=%d txdma=%u head=%u tail=%u glo=%08x\n",
             (unsigned)fc, (unsigned)(24 + bodylen), r,
             (unsigned)mt_rr(d, d->tx_data.ring_addr + 0x0c),
             (unsigned)d->tx_data.head, (unsigned)d->tx_data.tail,
             (unsigned)mt_rr(d, MT_WFDMA0_GLO_CFG));
    return r;
}

static int send_auth(struct mt_dev *d)
{
    u8 body[6];
    put_unaligned_le16(0, body);
    put_unaligned_le16(1, body + 2);
    put_unaligned_le16(0, body + 4);
    return mgmt_send(d, FC_MGMT_AUTH, d->cur_ap.bssid, body, sizeof(body));
}

static const u8 rates_24[] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
static const u8 rates_ext[] = { 0x30, 0x48, 0x60, 0x6c };
static const u8 rates_5[] = { 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };

static u32 build_assoc_ies(struct mt_dev *d, u8 *p)
{
    struct mt_ap_info *ap = &d->cur_ap;
    u8 *start = p;

    *p++ = 0;
    *p++ = ap->ssid_len;
    memcpy(p, ap->ssid, ap->ssid_len);
    p += ap->ssid_len;

    if (ap->band) {
        *p++ = 1; *p++ = 8; memcpy(p, rates_5, 8); p += 8;
    } else {
        *p++ = 1; *p++ = 8; memcpy(p, rates_24, 8); p += 8;
        *p++ = 50; *p++ = 4; memcpy(p, rates_ext, 4); p += 4;
    }
    if (ap->has_rsn && ap->rsn_ie_len) {
        memcpy(p, ap->rsn_ie, ap->rsn_ie_len);
        p += ap->rsn_ie_len;
    }
    if (ap->ht_supported) {
        *p++ = 45;
        *p++ = 26;
        put_unaligned_le16(ap->ht_cap, p); p += 2;
        *p++ = (u8)((ap->ht_ampdu_density << 2) | ap->ht_ampdu_factor);
        memset(p, 0, 16);
        memcpy(p, ap->ht_mcs, 10);
        p += 16;
        memset(p, 0, 7);            /* ext cap + txbf + asel */
        p += 7;
    }
    if (ap->vht_supported) {
        *p++ = 191;
        *p++ = 12;
        put_unaligned_le32(ap->vht_cap, p); p += 4;
        put_unaligned_le16(ap->vht_rx_mcs_map, p); p += 2;
        put_unaligned_le16(0, p); p += 2;
        put_unaligned_le16(ap->vht_tx_mcs_map, p); p += 2;
        put_unaligned_le16(0, p); p += 2;
    }
    if (ap->ht_supported || ap->vht_supported) {
        *p++ = 221;                 /* WMM info element */
        *p++ = 7;
        *p++ = 0x00; *p++ = 0x50; *p++ = 0xf2;
        *p++ = 2; *p++ = 0; *p++ = 1; *p++ = 0;
    }
    return (u32)(p - start);
}

static int send_assoc(struct mt_dev *d)
{
    struct mt_ap_info *ap = &d->cur_ap;
    u8 body[400];
    u8 *p = body;
    u16 capab = 0x0001 | (u16)(ap->capab & 0x0420);
    if (ap->has_rsn)
        capab |= 0x0010;

    put_unaligned_le16(capab, p);
    put_unaligned_le16(10, p + 2);
    p += 4;
    p += build_assoc_ies(d, p);
    return mgmt_send(d, FC_MGMT_ASSOC_REQ, ap->bssid, body, (u32)(p - body));
}

/* ---------------- EAPOL / WPA2 ---------------- */

static u64 xrstate;

static u32 xrand(void)
{
    u64 x;
    __asm__ volatile("rdtsc" : "=A"(x));
    xrstate ^= x + 0x9e3779b97f4a7c15ULL;
    xrstate ^= xrstate << 13;
    xrstate ^= xrstate >> 7;
    xrstate ^= xrstate << 17;
    return (u32)xrstate;
}

static void prf_sha1(const u8 *key, u32 key_len, const char *label,
                     const u8 *data, u32 data_len, u8 *out, u32 out_len)
{
    u8 buf[160];
    u8 digest[20];
    u32 i, pos = 0, llen = (u32)strlen(label);

    for (i = 0; pos < out_len; i++) {
        u32 n;
        memcpy(buf, label, llen);
        buf[llen] = 0;
        memcpy(buf + llen + 1, data, data_len);
        buf[llen + 1 + data_len] = (u8)i;
        sha1_hmac(key, (int)key_len, buf, (int)(llen + 1 + data_len + 1),
                  digest);
        n = out_len - pos > 20 ? 20 : out_len - pos;
        memcpy(out + pos, digest, n);
        pos += n;
    }
}

static void derive_ptk(struct mt_dev *d)
{
    u8 data[76];
    const u8 *aa = d->cur_ap.bssid, *sa = d->mac;
    const u8 *an = d->anonce, *sn = d->snonce;
    int i;

    if (memcmp(aa, sa, 6) <= 0) {
        memcpy(data, aa, 6);
        memcpy(data + 6, sa, 6);
    } else {
        memcpy(data, sa, 6);
        memcpy(data + 6, aa, 6);
    }
    if (memcmp(an, sn, 32) <= 0) {
        memcpy(data + 12, an, 32);
        memcpy(data + 44, sn, 32);
    } else {
        memcpy(data + 12, sn, 32);
        memcpy(data + 44, an, 32);
    }
    (void)i;
    prf_sha1(d->pmk, 32, "Pairwise key expansion", data, sizeof(data),
             d->ptk, 64);
    d->have_ptk = true;
}

static int eapol_tx(struct mt_dev *d, const u8 *eapol, u32 len)
{
    u8 eth[14 + 256];
    int r;

    if (len > 256)
        return -1;
    memcpy(eth, d->cur_ap.bssid, 6);
    memcpy(eth + 6, d->mac, 6);
    eth[12] = 0x88;
    eth[13] = 0x8e;
    memcpy(eth + 14, eapol, len);
    r = mt_data_tx_eapol(d, eth, 14 + len);
    brcm_log("mt: eapol tx len=%u r=%d dma=%u h=%u t=%u\n",
             (unsigned)(14 + len), r,
             (unsigned)mt_rr(d, d->tx_data.ring_addr + 0x0c),
             (unsigned)d->tx_data.head, (unsigned)d->tx_data.tail);
    return r == 0 ? (int)len : -1;
}

static int eapol_send_resp(struct mt_dev *d, u16 ki, const u8 *replay,
                           const u8 *nonce, const u8 *kdata, u16 kdlen)
{
    u8 f[192];
    u8 *p = f;
    u32 len = 95 + kdlen;

    *p++ = 2;
    *p++ = 3;
    put_unaligned_le16((u16)((len >> 8) | (len << 8)), p);
    p += 2;
    *p++ = 2;
    put_unaligned_le16((u16)((ki >> 8) | (ki << 8)), p);
    p += 2;
    put_unaligned_le16(16 << 8, p);
    p += 2;
    memcpy(p, replay, 8);
    p += 8;
    memcpy(p, nonce, 32);
    p += 32;
    memset(p, 0, 16 + 8 + 8);
    p += 32;
    memset(p, 0, 16);
    p += 16;
    *p++ = (u8)(kdlen >> 8);
    *p++ = (u8)kdlen;
    if (kdlen) {
        memcpy(p, kdata, kdlen);
        p += kdlen;
    }
    {
        u8 digest[20];
        sha1_hmac(d->ptk, 16, f, (int)(p - f), digest);
        memcpy(f + 81, digest, 16);
        {
            static int mlog;
            if (mlog < 1) {
                mlog++;
                brcm_log("mt: msg2 ki=%04x len=%u\n", (unsigned)ki,
                         (unsigned)(p - f));
                log_hex("msg2mic", digest, 16);
                log_hex("msg2nonce", f + 17, 32);
            }
        }
    }
    return eapol_tx(d, f, (u32)(p - f));
}

static int eapol_extract_gtk(struct mt_dev *d, const u8 *kdata, u32 kdlen,
                             u8 *gtk_id)
{
    u8 plain[128];
    u32 i;

    if (kdlen < 16 || kdlen - 8 > sizeof(plain) || (kdlen & 7))
        return -1;
    if (aes_key_unwrap(d->ptk + 16, kdata, kdlen, plain))
        return -2;
    for (i = 0; i + 2 <= kdlen - 8;) {
        u8 id = plain[i], len = plain[i + 1];
        if (i + 2 + len > kdlen - 8)
            break;
        if (id == 0xdd && len >= 22 && plain[i + 2] == 0x00 &&
            plain[i + 3] == 0x0f && plain[i + 4] == 0xac &&
            plain[i + 5] == 0x01) {
            *gtk_id = plain[i + 6] & 3;
            memcpy(d->gtk, plain + i + 8, 16);
            d->have_gtk = true;
            return 0;
        }
        i += 2 + len;
    }
    return -3;
}

static bool eapol_mic_ok(struct mt_dev *d, const u8 *f, u32 len)
{
    u8 tmp[256];
    u8 digest[20];

    if (len > sizeof(tmp))
        return false;
    memcpy(tmp, f, len);
    memset(tmp + 81, 0, 16);
    sha1_hmac(d->ptk, 16, tmp, (int)len, digest);
    return !memcmp(digest, f + 81, 16);
}

void mt_mlme_rx_eapol(struct mt_dev *d, const u8 *eapol, u32 len)
{
    const u8 *f = eapol;
    u16 ki, kdlen;
    const u8 *nonce, *replay, *kdata;
    u8 gtk_id = 0;
    u8 zero_nonce[32];
    int ret;

    memset(zero_nonce, 0, sizeof(zero_nonce));
    if (d->state != MT_STATE_EAPOL && d->state != MT_STATE_CONNECTED)
        return;
    if (len < 99 || f[1] != 3 || f[4] != 2)
        return;
    ki = (u16)((f[5] << 8) | f[6]);
    if ((ki & KI_VER_MSK) != 2)
        return;
    replay = f + 9;
    nonce = f + 17;
    kdlen = (u16)((f[97] << 8) | f[98]);
    kdata = f + 99;
    if (99 + kdlen > len)
        return;

    if ((ki & KI_PAIRWISE) && (ki & KI_ACK) && !(ki & KI_MIC)) {
        int i;
        u32 *s = (u32 *)d->snonce;
        if (d->state != MT_STATE_EAPOL)
            return;
        memcpy(d->anonce, nonce, 32);
        memcpy(d->replay_ctr, replay, 8);
        for (i = 0; i < 8; i++)
            s[i] = xrand();
        derive_ptk(d);
        d->eapol_msg = 3;
        {
            static int elog;
            if (elog < 1) {
                elog++;
                log_hex("anonce", d->anonce, 32);
                log_hex("snonce", d->snonce, 32);
                log_hex("replay", d->replay_ctr, 8);
                log_hex("pmk", d->pmk, 32);
                log_hex("ptk", d->ptk, 32);
                log_hex("rsnie", d->cur_ap.rsn_ie, d->cur_ap.rsn_ie_len);
            }
        }
        brcm_log("mt: eapol msg1 -> msg2\n");
        {
            int er = eapol_send_resp(d, 0x010a, replay, d->snonce,
                                     d->cur_ap.rsn_ie, d->cur_ap.rsn_ie_len);
            brcm_log("mt: msg2 send ret=%d ie_len=%u\n", er,
                     (unsigned)d->cur_ap.rsn_ie_len);
        }
        return;
    }

    if ((ki & KI_PAIRWISE) && (ki & KI_MIC) && (ki & KI_ACK)) {
        if (d->eapol_msg != 3 || !d->have_ptk)
            return;
        if (!(ki & KI_SECURE) || !(ki & KI_ENCRYPTED))
            return;
        if (!eapol_mic_ok(d, f, 99 + kdlen)) {
            brcm_log("mt: eapol msg3 mic mismatch\n");
            return;
        }
        if (eapol_extract_gtk(d, kdata, kdlen, &gtk_id)) {
            brcm_log("mt: eapol no gtk\n");
            return;
        }
        eapol_send_resp(d, 0x030a, replay, zero_nonce, NULL, 0);

        d->cipher_set = true;
        ret = mt_mcu_bss_info(d, true);
        if (ret)
            brcm_log("mt: bss cipher update failed %d\n", ret);
        ret = mt_mcu_sta_key(d, true, 0, d->ptk + 32, 16, true);
        if (ret) {
            brcm_log("mt: ptk install failed %d\n", ret);
            return;
        }
        d->pairwise_key_set = true;
        ret = mt_mcu_sta_key(d, true, gtk_id, d->gtk, 16, false);
        if (ret)
            brcm_log("mt: gtk install failed %d\n", ret);
        d->gtk_id = gtk_id;
        d->eapol_msg = 0;
        d->state = MT_STATE_CONNECTED;
        brcm_log("mt: connected\n");
        return;
    }

    if (!(ki & KI_PAIRWISE) && (ki & KI_MIC) && (ki & KI_ACK)) {
        if (!d->have_ptk || !(ki & KI_SECURE) || !(ki & KI_ENCRYPTED))
            return;
        if (!eapol_mic_ok(d, f, 99 + kdlen))
            return;
        if (eapol_extract_gtk(d, kdata, kdlen, &gtk_id))
            return;
        eapol_send_resp(d, 0x0302, replay, zero_nonce, NULL, 0);
        mt_mcu_sta_key(d, true, gtk_id, d->gtk, 16, false);
        return;
    }
}

void mt_mlme_rx_mgmt(struct mt_dev *d, const u8 *frame, u32 len, s8 rssi)
{
    u16 fc, st;

    (void)rssi;
    if (len < 24)
        return;
    fc = get_unaligned_le16(frame);
    {
        u8 sub = (u8)((fc & 0xf0) >> 4);
        if (sub == 0xb || sub == 0x0 || sub == 0x1 || sub == 0xa || sub == 0xc)
            brcm_log("mt: rx mgmt fc=%04x len=%u a3=%02x:%02x:%02x:%02x:%02x:%02x\n",
                     (unsigned)fc, (unsigned)len, frame[16], frame[17],
                     frame[18], frame[19], frame[20], frame[21]);
    }
    switch (fc & 0x00fc) {
    case FC_MGMT_AUTH:
        if (len < 30 || memcmp(frame + 16, d->cur_ap.bssid, 6))
            return;
        st = get_unaligned_le16(frame + 24 + 4);
        if (st == 0)
            d->auth_ok = true;
        else {
            brcm_log("mt: auth status=%u\n", (unsigned)st);
            d->conn_fail = true;
        }
        break;
    case FC_MGMT_ASSOC_RESP:
        if (len < 30 || memcmp(frame + 16, d->cur_ap.bssid, 6))
            return;
        st = get_unaligned_le16(frame + 24 + 2);
        if (st == 0) {
            d->aid = get_unaligned_le16(frame + 24 + 4) & 0x3fff;
            d->assoc_ok = true;
        } else {
            brcm_log("mt: assoc status=%u\n", (unsigned)st);
            d->conn_fail = true;
        }
        break;
    case FC_MGMT_DEAUTH:
    case FC_MGMT_DISASSOC:
        if (len < 26 || memcmp(frame + 16, d->cur_ap.bssid, 6))
            return;
        brcm_log("mt: deauth/disassoc by AP\n");
        if (d->state >= MT_STATE_AUTH) {
            d->conn_fail = true;
            if (d->state >= MT_STATE_EAPOL)
                d->state = MT_STATE_FW_LOADED;
        }
        break;
    default:
        break;
    }
}

int mt_mlme_connect_ap(struct mt_dev *d, int idx, const char *ssid, const char *pass)
{
    int ret, waited;

    if (d->state != MT_STATE_FW_LOADED)
        return -1;
    if (idx < 0 || idx >= d->n_aps)
        return -2;
    d->cur_ap = d->aps[idx];
    d->aid = 0;
    d->auth_ok = d->assoc_ok = d->conn_fail = false;
    d->have_ptk = d->have_gtk = d->pairwise_key_set = false;
    d->cipher_set = false;
    d->eapol_msg = 0;
    d->mgmt_seq = 0;

    brcm_log("mt: connecting %s ch=%u bw=%u band=%u rssi=%d akm=%u pair=%u\n",
             ssid, (unsigned)d->cur_ap.channel, (unsigned)d->cur_ap.bw,
             (unsigned)d->cur_ap.band, d->cur_ap.rssi,
             (unsigned)d->cur_ap.rsn_akm, (unsigned)d->cur_ap.rsn_pairwise);
    brcm_log("mt: ap bi=%u dtim=%u center=%u\n",
             (unsigned)d->cur_ap.bi, (unsigned)d->cur_ap.dtim_period,
             (unsigned)d->cur_ap.center_chan);

    if (pass && strlen(pass) == 64) {
        int i;
        for (i = 0; i < 32; i++) {
            const char *h = pass + i * 2;
            int hi = (h[0] >= 'a') ? h[0] - 'a' + 10 :
                     (h[0] >= 'A') ? h[0] - 'A' + 10 : h[0] - '0';
            int lo = (h[1] >= 'a') ? h[1] - 'a' + 10 :
                     (h[1] >= 'A') ? h[1] - 'A' + 10 : h[1] - '0';
            d->pmk[i] = (u8)((hi << 4) | lo);
        }
    } else if (pass) {
        PKCS5_PBKDF2_HMAC((const unsigned char *)pass, strlen(pass),
                          d->cur_ap.ssid, d->cur_ap.ssid_len, 4096, 32,
                          d->pmk);
    }
    brcm_log("mt: pmk ready\n");

    ret = mt_mcu_set_chctx(d);
    if (ret) { brcm_log("mt: chctx failed %d\n", ret); return -3; }
    ret = mt_mcu_bss_info(d, false);
    if (ret) { brcm_log("mt: bss pre failed %d\n", ret); return -4; }
    ret = mt_mcu_sta_add(d, false);
    if (ret) { brcm_log("mt: sta pre failed %d\n", ret); return -5; }

    d->state = MT_STATE_AUTH;
    ret = mt_mcu_roc_acquire(d, 3000);
    brcm_log("mt: roc before auth ret=%d\n", ret);
    if (send_auth(d)) { brcm_log("mt: tx auth failed\n"); goto fail; }
    for (waited = 0; waited < 2000; waited += 2) {
        poll_all(d);
        if (waited % 200 == 0)
            brcm_log("mt: auth wait %d txdma=%u head=%u tail=%u\n", waited,
                     (unsigned)mt_rr(d, d->tx_data.ring_addr + 0x0c),
                     (unsigned)d->tx_data.head, (unsigned)d->tx_data.tail);
        if (d->auth_ok || d->conn_fail)
            break;
        usleep(2000);
    }
    if (!d->auth_ok) { brcm_log("mt: auth timeout\n"); goto fail; }
    brcm_log("mt: auth ok\n");
    mt_mcu_roc_abort(d);

    d->state = MT_STATE_ASSOC;
    ret = mt_mcu_roc_acquire(d, 3000);
    brcm_log("mt: roc before assoc ret=%d\n", ret);
    if (send_assoc(d)) { brcm_log("mt: tx assoc failed\n"); goto fail; }
    for (waited = 0; waited < 4000; waited += 2) {
        poll_all(d);
        if (d->assoc_ok || d->conn_fail)
            break;
        usleep(2000);
    }
    if (!d->assoc_ok) { brcm_log("mt: assoc timeout\n"); goto fail; }
    brcm_log("mt: assoc ok aid=%u\n", (unsigned)d->aid);

    ret = mt_mcu_bss_info(d, true);
    if (ret) { brcm_log("mt: bss enable failed %d\n", ret); goto fail; }
    ret = mt_mcu_sta_add(d, true);
    if (ret) { brcm_log("mt: sta assoc failed %d\n", ret); goto fail; }
    ret = mt_mcu_bss_bcnft(d);
    brcm_log("mt: bcnft ret=%d\n", ret);
    ret = mt_mcu_set_rx_ps(d, 0);
    brcm_log("mt: rx_ps0 ret=%d\n", ret);

    if (!d->cur_ap.has_rsn) {
        d->state = MT_STATE_CONNECTED;
        brcm_log("mt: connected (open)\n");
        return 0;
    }

    d->state = MT_STATE_EAPOL;
    d->eapol_msg = 0;
    for (waited = 0; waited < 8000; waited += 2) {
        poll_all(d);
        if (d->state == MT_STATE_CONNECTED)
            break;
        if (d->conn_fail)
            break;
        usleep(2000);
    }
    if (d->state != MT_STATE_CONNECTED) {
        brcm_log("mt: 4-way handshake timeout\n");
        goto fail;
    }
    mt_mcu_roc_abort(d);
    ret = mt_mcu_set_rx_ps(d, 0);
    brcm_log("mt: rx_ps0 post ret=%d\n", ret);
    ret = mt_mcu_bss_pm_disable(d);
    brcm_log("mt: pm_disable post ret=%d\n", ret);
    ret = mt_mcu_set_rxfilter(d, 0, 1, 0x800);
    brcm_log("mt: rxfilter clr ret=%d\n", ret);
    ret = mt_mcu_set_deep_sleep(d, false);
    brcm_log("mt: keepfullpwr post ret=%d\n", ret);
    return 0;

fail:
    d->last_error = -1;
    mt_mcu_roc_abort(d);
    d->state = MT_STATE_FW_LOADED;
    d->cipher_set = false;
    d->pairwise_key_set = false;
    mt_mcu_sta_remove(d);
    return -8;
}

int mt_mlme_connect(struct mt_dev *d, const char *ssid, const char *pass)
{
    int idx = mt_mlme_find_ap(d, ssid);
    if (idx < 0) {
        brcm_log("mt: %s not found in scan (%d aps)\n", ssid, d->n_aps);
        return -2;
    }
    return mt_mlme_connect_ap(d, idx, ssid, pass);
}

void mt_mlme_disconnect(struct mt_dev *d)
{
    if (d->state < MT_STATE_AUTH)
        return;
    d->state = MT_STATE_FW_LOADED;
    d->cipher_set = false;
    d->pairwise_key_set = false;
    mt_mcu_sta_remove(d);
}
