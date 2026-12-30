/*
 * main.c - /dev/wl0 vdevice glue for the MT7925 WLAN driver.
 *
 * netd talks to us as a char device: reads return one ethernet frame,
 * writes carry ether_tap's batched [u16 len][frame] entries. xwifi /
 * wificonf drive scan/connect through dev.cmd. All firmware/hardware
 * access is owned by a single worker thread (async dev.cmd).
 */
#include <ewoksys/vdevice.h>
#include <ewoksys/vfsc.h>
#include <ewoksys/kernel_tic.h>
#include <ewoksys/netdev.h>
#include <tinyjson/tinyjson.h>

#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#include "mt7925/mt7925.h"
#include "utils/log.h"
#include "utils/config.h"
#include "utils/qbuf.h"

#define WLAN_CMD_NONE    0
#define WLAN_CMD_SCAN    1
#define WLAN_CMD_CONNECT 2
#define WLAN_CMD_TEMP    3

#define AUTO_RETRY_MS    10000
#define TXQ_FRAMES       128

static struct mt_dev _mt_dev;
struct mt_dev *mt = &_mt_dev;

static queue_buffer_t *txq;
static pthread_mutex_t cmd_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_t worker_tid;
static bool worker_started;
static int init_error;
static bool brought_up;
static bool scan_ready;
static char cur_ssid[33];
static uint32_t next_auto_ms;
static bool manual_connect;
static volatile bool temp_done;
static volatile int temp_result;
static int link_gen;
static const char *log_path;
static vdevice_t *wdev;

static void fmt_mac(const u8 *m, char *out, int out_len)
{
    snprintf(out, out_len, "%02x:%02x:%02x:%02x:%02x:%02x",
             m[0], m[1], m[2], m[3], m[4], m[5]);
}

static const char *state_name(void)
{
    if (init_error)
        return "idle";
    switch (mt->state) {
    case MT_STATE_SCANNING:
        return "scanning";
    case MT_STATE_AUTH:
    case MT_STATE_ASSOC:
    case MT_STATE_EAPOL:
        return "connecting";
    case MT_STATE_CONNECTED:
        return "connected";
    case MT_STATE_FW_LOADED:
        return "idle";
    default:
        return "unknown";
    }
}

static void ap_security(const struct mt_ap_info *ap, char *auth, char *cipher)
{
    if (!ap->has_rsn) {
        strcpy(auth, "open");
        cipher[0] = 0;
        return;
    }
    if (ap->rsn_akm == 2 && ap->rsn_pairwise == 4) {
        strcpy(auth, "WPA2-PSK");
        strcpy(cipher, "CCMP");
    } else if (ap->rsn_akm == 2) {
        strcpy(auth, "WPA2-PSK");
        cipher[0] = 0;
    } else {
        strcpy(auth, "WPA2");
        cipher[0] = 0;
    }
}

static bool ap_in_scan(const char *ssid)
{
    int i;
    for (i = 0; i < mt->n_aps; i++) {
        struct mt_ap_info *ap = &mt->aps[i];
        if (ap->ssid_len && !strcmp((const char *)ap->ssid, ssid))
            return true;
    }
    return false;
}

/* ---------------- worker-only operations ---------------- */

static int do_scan(void)
{
    int ret;

    if (mt->state != MT_STATE_FW_LOADED)
        return -1;
    scan_ready = false;
    ret = mt_mlme_scan_start(mt);
    if (ret)
        return ret;
    scan_ready = true;
    brcm_log("wland: scan done, %d APs\n", mt->n_aps);
    brcm_log_flush();
    return 0;
}

static int do_connect(const char *ssid, const char *cred)
{
    int ret;

    if (mt->state == MT_STATE_CONNECTED) {
        pthread_mutex_lock(&cmd_mutex);
        bool same = !strcmp(cur_ssid, ssid);
        pthread_mutex_unlock(&cmd_mutex);
        if (same)
            return 0;
        mt_mlme_disconnect(mt);
    }
    if (!ap_in_scan(ssid) && do_scan())
        return -1;

    pthread_mutex_lock(&cmd_mutex);
    snprintf(cur_ssid, sizeof(cur_ssid), "%s", ssid);
    pthread_mutex_unlock(&cmd_mutex);

    ret = mt_mlme_connect(mt, ssid, cred);
    if (ret) {
        pthread_mutex_lock(&cmd_mutex);
        cur_ssid[0] = 0;
        pthread_mutex_unlock(&cmd_mutex);
        brcm_log("wland: connect %s failed %d\n", ssid, ret);
        brcm_log_flush();
        return ret;
    }
    link_gen++;
    brcm_log("wland: connected %s\n", ssid);
    brcm_log_flush();
    return 0;
}

static void auto_connect_step(void)
{
    int idx;

    if (init_error || mt->state != MT_STATE_FW_LOADED)
        return;
    if ((int32_t)(kernel_tic_ms(0) - next_auto_ms) < 0)
        return;
    next_auto_ms = kernel_tic_ms(0) + AUTO_RETRY_MS;

    if (do_scan())
        return;
    for (idx = 0; ; idx++) {
        const char *ssid = config_get_ssid(idx);
        const char *cred;

        if (!ssid)
            break;
        cred = config_get_pmk(idx);
        if (!cred)
            cred = config_get_passwd(idx);
        if (!cred || !ap_in_scan(ssid))
            continue;
        brcm_log("wland: auto-connect %s\n", ssid);
        if (do_connect(ssid, cred) == 0)
            return;
    }
}

static void run_pending_cmd(void)
{
    int cmd;
    char ssid[33], pass[65];

    pthread_mutex_lock(&cmd_mutex);
    cmd = mt->pending_cmd;
    mt->pending_cmd = WLAN_CMD_NONE;
    memcpy(ssid, mt->cmd_ssid, sizeof(ssid));
    memcpy(pass, mt->cmd_pass, sizeof(pass));
    pthread_mutex_unlock(&cmd_mutex);

    if (cmd == WLAN_CMD_SCAN) {
        if (mt->state == MT_STATE_FW_LOADED)
            mt->cmd_result = do_scan();
        else
            mt->cmd_result = scan_ready ? 0 : -1;
        return;
    }
    if (cmd == WLAN_CMD_TEMP) {
        int tr = mt_mcu_get_temperature(mt);
        pthread_mutex_lock(&cmd_mutex);
        temp_result = tr;
        temp_done = true;
        pthread_mutex_unlock(&cmd_mutex);
        return;
    }
    if (cmd == WLAN_CMD_CONNECT) {
        if (!ssid[0] || !pass[0]) {
            mt->cmd_result = -1;
            return;
        }
        manual_connect = true;
        mt->cmd_result = do_connect(ssid, pass);
        if (mt->cmd_result == 0) {
            config_save_network(ssid, pass);
            next_auto_ms = kernel_tic_ms(0) + AUTO_RETRY_MS;
        }
        manual_connect = false;
        return;
    }
}

static u8 hold_frame[1600];
static int hold_len;

static void drain_txq(void)
{
    u8 frame[1600];
    int n = 0;

    if (mt->state != MT_STATE_CONNECTED || !txq)
        return;
    if (hold_len) {
        if (mt_data_tx(mt, hold_frame, (u32)hold_len) < 0)
            return;
        hold_len = 0;
    }
    while (n < 32 && queue_buffer_check(txq) > 0) {
        int len = queue_buffer_pop(txq, frame, sizeof(frame));
        if (len <= 0)
            break;
        if (mt_data_tx(mt, frame, (u32)len) < 0) {
            memcpy(hold_frame, frame, (u32)len);
            hold_len = len;
            break;
        }
        n++;
    }
}

static void *wlan_worker(void *p)
{
    uint32_t last_flush = 0, last_rx_seq = 0;
    int idle_loops = 0;
    int prev_state = 0;
    (void)p;
    while (1) {
        int active, rx_cnt, tx_depth, tx_before;
        int was_connected;
        mt_mcu_poll_events(mt);
        mt_data_poll(mt);
        tx_before = txq ? queue_buffer_check(txq) : 0;
        drain_txq();
        run_pending_cmd();
        if (!manual_connect)
            auto_connect_step();
        if (log_path) {
            uint32_t now = kernel_tic_ms(0);
            if ((int32_t)(now - last_flush) >= 500) {
                last_flush = now;
                brcm_log_flush();
            }
        }
        rx_cnt = mt_data_rx_pending();
        tx_depth = txq ? queue_buffer_check(txq) : 0;
        if (mt->rx_seq != last_rx_seq) {
            last_rx_seq = mt->rx_seq;
            if (wdev)
                vfs_wakeup(wdev->mnt_info.node, VFS_EVT_RD);
        }
        was_connected = prev_state == MT_STATE_CONNECTED;
        if (wdev && mt->state == MT_STATE_CONNECTED && !was_connected)
            vfs_wakeup(wdev->mnt_info.node, VFS_EVT_WR);
        if (wdev && tx_before >= TXQ_FRAMES - 8 && tx_depth < TXQ_FRAMES - 8)
            vfs_wakeup(wdev->mnt_info.node, VFS_EVT_WR);
        prev_state = (int)mt->state;
        active = hold_len || tx_depth > 0 || rx_cnt > 0;
        if (mt->state == MT_STATE_CONNECTED) {
            if (active) {
                idle_loops = 0;
                usleep(50);
            } else if (idle_loops < 10) {
                idle_loops++;
                usleep(50);
            } else {
                usleep(400);
            }
        } else {
            usleep(1000);
        }
    }
    return NULL;
}

/* ---------------- vdevice ---------------- */

static int net_read(vdevice_t *dev, int fd, int from_pid, fsinfo_t *node,
                    void *buf, int size, off_t offset, void *p)
{
    (void)dev; (void)fd; (void)from_pid; (void)node; (void)p;
    if (offset == NETDEV_RX_BATCH_OFFSET) {
        u8 *out = (u8 *)buf;
        int total = 0, frames = 0;
        static int bdbg;
        while (frames < (int)NETDEV_RX_BATCH_FRAMES && total + 2 <= size) {
            u8 frame[1600];
            int len = mt_data_rx_pop(frame, sizeof(frame));
            if (len <= 0)
                break;
            if (total + 2 + len > size)
                break;
            out[total] = (u8)len;
            out[total + 1] = (u8)(len >> 8);
            memcpy(out + total + 2, frame, (size_t)len);
            total += 2 + len;
            frames++;
        }
        if (total > 0 && bdbg < 3) {
            bdbg++;
            brcm_dbg("wland: batch read frames=%d bytes=%d\n", frames, total);
        }
        return total > 0 ? total : VFS_ERR_RETRY;
    }
    {
        int len = mt_data_rx_pop(buf, size);
        return len > 0 ? len : VFS_ERR_RETRY;
    }
}

static int net_write(vdevice_t *dev, int fd, int from_pid, fsinfo_t *node,
                     const void *buf, int size, off_t offset, void *p)
{
    const u8 *in = (const u8 *)buf;
    int off = 0;
    (void)dev; (void)fd; (void)from_pid; (void)node; (void)offset; (void)p;

    {
        static int wcnt;
        if (wcnt < 12) {
            wcnt++;
            int fl = size >= 2 ? (in[0] | (in[1] << 8)) : 0;
            brcm_dbg("wland: net_write size=%d first_len=%d state=%d txq=%d\n",
                     size, fl, (int)mt->state, txq ? queue_buffer_check(txq) : -1);
        }
    }
    if (mt->state != MT_STATE_CONNECTED || !txq)
        return VFS_ERR_RETRY;
    while (off + 2 <= size) {
        int flen = in[off] | (in[off + 1] << 8);
        if (flen <= 0 || flen > 1514 || off + 2 + flen > size)
            break;
        if (queue_buffer_check(txq) >= TXQ_FRAMES - 8)
            break;
        if (queue_buffer_push(txq, (u8 *)in + off + 2, flen) != flen)
            break;
        off += 2 + flen;
    }
    return off > 0 ? off : VFS_ERR_RETRY;
}

static int net_dcntl(vdevice_t *dev, int from_pid, int cmd, proto_t *in,
                     proto_t *ret, void *p)
{
    (void)dev; (void)from_pid; (void)in; (void)p;

    switch (cmd) {
    case 0:
        if (mt->state < MT_STATE_FW_LOADED)
            return VFS_ERR_RETRY;
        PF->add(ret, mt->mac, 6);
        break;
    case 1:
        PF->addi(ret, mt_data_rx_pending());
        break;
    case 2:
        PF->addi(ret, (int)mt->state);
        break;
    case NETDEV_LINK_QUERY:
        PF->addi(ret, link_gen);
        break;
    case NETDEV_RX_BATCH_QUERY:
        {
            static int qdbg;
            if (qdbg < 1) {
                qdbg++;
                brcm_dbg("wland: rx batch query from %d\n", from_pid);
            }
        }
        PF->addi(ret, NETDEV_RX_BATCH_V1);
        break;
    default:
        break;
    }
    return 0;
}

static uint32_t net_check_poll_events(vdevice_t *dev, int fd, int from_pid,
                                      fsinfo_t *node, void *p)
{
    (void)dev; (void)fd; (void)from_pid; (void)node; (void)p;
    uint32_t events = 0;

    if (mt_data_rx_pending() > 0)
        events |= VFS_EVT_RD;
    if (mt->state == MT_STATE_CONNECTED && txq &&
        queue_buffer_check(txq) < TXQ_FRAMES - 16)
        events |= VFS_EVT_WR;
    return events;
}

/* ---------------- dev.cmd ---------------- */

static char *state_json(void)
{
    json_var_t *obj = json_var_new_obj(NULL, NULL);
    char mac[18] = "", bssid[18] = "", auth[32] = "", cipher[24] = "";
    char ssid[33];
    char *ret;
    int channel = 0, rssi = 0;

    if (!obj)
        return NULL;
    pthread_mutex_lock(&cmd_mutex);
    memcpy(ssid, cur_ssid, sizeof(ssid));
    pthread_mutex_unlock(&cmd_mutex);

    if (mt->state >= MT_STATE_FW_LOADED)
        fmt_mac(mt->mac, mac, sizeof(mac));
    if (mt->state >= MT_STATE_AUTH) {
        fmt_mac(mt->cur_ap.bssid, bssid, sizeof(bssid));
        channel = mt->cur_ap.channel;
        rssi = mt->cur_ap.rssi;
        ap_security(&mt->cur_ap, auth, cipher);
    }

    json_var_add(obj, "state", json_var_new_str(state_name()));
    json_var_add(obj, "ok", json_var_new_bool(init_error == 0));
    json_var_add(obj, "error", json_var_new_int(init_error));
    json_var_add(obj, "ssid", json_var_new_str(ssid));
    json_var_add(obj, "mac", json_var_new_str(mac));
    json_var_add(obj, "mac_ready", json_var_new_bool(mac[0] != 0));
    json_var_add(obj, "bssid", json_var_new_str(bssid));
    json_var_add(obj, "rssi", json_var_new_int(rssi));
    json_var_add(obj, "channel", json_var_new_int(channel));
    json_var_add(obj, "auth", json_var_new_str(auth));
    json_var_add(obj, "cipher", json_var_new_str(cipher));
    json_var_add(obj, "ip", json_var_new_str(""));
    json_var_add(obj, "ip_ready", json_var_new_bool(false));
    json_var_add(obj, "scan_ready", json_var_new_bool(scan_ready));
    json_var_add(obj, "reason",
                 json_var_new_str(init_error ? "init failed" : "none"));
    ret = json_var_to_cstr(obj);
    json_var_unref(obj);
    return ret;
}

static char *list_json(void)
{
    json_var_t *arr = json_var_new_array();
    char ssid[33];
    char *ret;
    int i;

    if (!arr)
        return NULL;
    pthread_mutex_lock(&cmd_mutex);
    memcpy(ssid, cur_ssid, sizeof(ssid));
    pthread_mutex_unlock(&cmd_mutex);

    for (i = 0; i < mt->n_aps; i++) {
        struct mt_ap_info *ap = &mt->aps[i];
        json_var_t *item;
        char bssid[18], auth[32], cipher[24];

        if (!ap->ssid_len)
            continue;
        fmt_mac(ap->bssid, bssid, sizeof(bssid));
        ap_security(ap, auth, cipher);
        item = json_var_new_obj(NULL, NULL);
        json_var_add(item, "id", json_var_new_int(i));
        json_var_add(item, "ssid", json_var_new_str((const char *)ap->ssid));
        json_var_add(item, "selected",
                     json_var_new_bool(ssid[0] &&
                         !strcmp((const char *)ap->ssid, ssid)));
        json_var_add(item, "bssid", json_var_new_str(bssid));
        json_var_add(item, "rssi", json_var_new_int(ap->rssi));
        json_var_add(item, "channel", json_var_new_int(ap->channel));
        json_var_add(item, "type", json_var_new_str("ESS"));
        json_var_add(item, "auth", json_var_new_str(auth));
        json_var_add(item, "cipher", json_var_new_str(cipher));
        json_var_array_add(arr, item);
    }
    ret = json_var_to_cstr(arr);
    json_var_unref(arr);
    return ret;
}

static char *enqueue_cmd(int cmd, const char *ssid, const char *pass)
{
    char *ret = (char *)malloc(128);
    if (!ret)
        return NULL;
    pthread_mutex_lock(&cmd_mutex);
    if (mt->pending_cmd != WLAN_CMD_NONE) {
        pthread_mutex_unlock(&cmd_mutex);
        snprintf(ret, 128, "busy: command in flight");
        return ret;
    }
    if (ssid)
        snprintf(mt->cmd_ssid, sizeof(mt->cmd_ssid), "%s", ssid);
    if (pass)
        snprintf(mt->cmd_pass, sizeof(mt->cmd_pass), "%s", pass);
    mt->pending_cmd = cmd;
    pthread_mutex_unlock(&cmd_mutex);
    snprintf(ret, 128, cmd == WLAN_CMD_SCAN ? "scan started"
                                            : "connect started: %s",
             ssid ? ssid : "");
    return ret;
}

static char *net_dev_cmd(vdevice_t *dev, int from_pid, int argc, char **argv,
                         void *p)
{
    char *ret;
    (void)dev; (void)from_pid; (void)p;

    if (argc <= 0 || !argv || !argv[0])
        return NULL;
    if (!strcmp(argv[0], "help")) {
        ret = (char *)malloc(384);
        if (ret)
            snprintf(ret, 384,
                     "help: show commands\n"
                     "log: show driver log\n"
                     "state: show current wlan state in json\n"
                     "temp: read MT7925 temperature in C\n"
                     "scan: trigger wifi scan\n"
                     "list: show cached scan results in json\n"
                     "connect <ssid> <passwd>: connect wifi with password\n");
        return ret;
    }
    if (!strcmp(argv[0], "log"))
        return brcm_get_log();
    if (!strcmp(argv[0], "temp")) {
        int i, done = 0, val = -1;
        ret = (char *)malloc(128);
        if (!ret)
            return NULL;
        if (init_error || !brought_up) {
            snprintf(ret, 128, "temp failed: init error %d", init_error);
            return ret;
        }
        pthread_mutex_lock(&cmd_mutex);
        if (mt->pending_cmd != WLAN_CMD_NONE) {
            pthread_mutex_unlock(&cmd_mutex);
            snprintf(ret, 128, "busy: command in flight");
            return ret;
        }
        temp_done = false;
        temp_result = -9999;
        mt->pending_cmd = WLAN_CMD_TEMP;
        pthread_mutex_unlock(&cmd_mutex);
        for (i = 0; i < 3000; i++) {
            pthread_mutex_lock(&cmd_mutex);
            done = temp_done;
            val = temp_result;
            pthread_mutex_unlock(&cmd_mutex);
            if (done)
                break;
            usleep(1000);
        }
        if (done)
            snprintf(ret, 128, "temp_c=%d", val);
        else
            snprintf(ret, 128, "temp timeout");
        return ret;
    }
    if (!strcmp(argv[0], "state"))
        return state_json();
    if (!strcmp(argv[0], "scan")) {
        if (init_error) {
            ret = (char *)malloc(64);
            if (ret)
                snprintf(ret, 64, "init failed: %d", init_error);
            return ret;
        }
        return enqueue_cmd(WLAN_CMD_SCAN, NULL, NULL);
    }
    if (!strcmp(argv[0], "list"))
        return list_json();
    if (!strcmp(argv[0], "connect")) {
        if (argc < 3 || !argv[1] || !argv[2]) {
            ret = (char *)malloc(128);
            if (ret)
                snprintf(ret, 128, "usage: connect <ssid> <passwd>");
            return ret;
        }
        return enqueue_cmd(WLAN_CMD_CONNECT, argv[1], argv[2]);
    }
    ret = (char *)malloc(96);
    if (ret)
        snprintf(ret, 96, "unknown command: %s\ntry: help", argv[0]);
    return ret;
}

/* ---------------- bring-up ---------------- */

static int wlan_bringup(void)
{
    int ret;

    if (init_error)
        return init_error;
    if (brought_up)
        return 0;
    memset(mt, 0, sizeof(*mt));
    ret = mt_core_probe(mt);
    if (ret) {
        brcm_log("wland: mt7925 not found / probe failed (%d)\n", ret);
        return ret;
    }
    ret = mt_mcu_init_hw(mt);
    if (ret) {
        brcm_log("wland: mcu init failed %d\n", ret);
        return ret;
    }
    ret = mt_mac_init(mt);
    if (ret) {
        brcm_log("wland: mac init failed %d\n", ret);
        return ret;
    }
    mt_mcu_fw_log_2_host(mt, 0);
    mt_mcu_set_channel_domain(mt);
    mt_mcu_set_rts_thresh(mt, 0x92b);
    mt_mcu_set_rxfilter(mt, 0x80000000u, 0, 0);
    ret = mt_mcu_dev_add(mt);
    if (ret) {
        brcm_log("wland: dev add failed %d\n", ret);
        return ret;
    }
    if (mt_data_init(mt)) {
        brcm_log("wland: data init failed\n");
        return -1;
    }
    txq = queue_buffer_alloc(TXQ_FRAMES, 1600);
    if (!txq) {
        brcm_log("wland: txq alloc failed\n");
        return -1;
    }
    mt->state = MT_STATE_FW_LOADED;
    brought_up = true;
    return 0;
}

static int net_mounted(vdevice_t *dev, ewokos_addr_t node, void *p)
{
    int ret;
    (void)node; (void)p;
    wdev = dev;

    ret = wlan_bringup();
    if (ret) {
        slog("wland: bring-up failed (%d)\n", ret);
        init_error = ret;
        brcm_log_flush();
        return -1;
    }
    slog("wland: mt7925 ready %02x:%02x:%02x:%02x:%02x:%02x\n",
         mt->mac[0], mt->mac[1], mt->mac[2], mt->mac[3], mt->mac[4], mt->mac[5]);

    config_init(NULL);
    mt->pending_cmd = WLAN_CMD_NONE;
    next_auto_ms = kernel_tic_ms(0);
    if (pthread_create(&worker_tid, NULL, wlan_worker, NULL) != 0) {
        init_error = -1;
        return -1;
    }
    worker_started = true;
    return 0;
}

/* ---------------- selftest path ---------------- */

static void dump_log_file(void)
{
    brcm_log_set_file("/mt7925-direct.log");
    brcm_log_flush();
}

static void dump_aps(void)
{
    int i;
    for (i = 0; i < mt->n_aps; i++) {
        struct mt_ap_info *ap = &mt->aps[i];
        if (!ap->ssid_len)
            continue;
        brcm_dbg("mt: ap %02x:%02x:%02x:%02x:%02x:%02x ssid=%s ch=%u b=%u rssi=%d rsn=%d akm=%u pair=%u ht=%d vht=%d bw=%u ctr=%u rates=%04x basic=%04x\n",
                 ap->bssid[0], ap->bssid[1], ap->bssid[2],
                 ap->bssid[3], ap->bssid[4], ap->bssid[5],
                 (const char *)ap->ssid, (unsigned)ap->channel,
                 (unsigned)ap->band, ap->rssi, ap->has_rsn ? 1 : 0,
                 (unsigned)ap->rsn_akm, (unsigned)ap->rsn_pairwise,
                 ap->ht_supported ? 1 : 0, ap->vht_supported ? 1 : 0,
                 (unsigned)ap->bw, (unsigned)ap->center_chan,
                 (unsigned)ap->supp_rates, (unsigned)ap->basic_rates);
    }
}

static int selftest(void)
{
    int ret, idx;

    log_init();
    brcm_log_set_file("/mt7925-direct.log");
    ret = wlan_bringup();
    brcm_log("mt: selftest bringup=%d\n", ret);
    if (ret) {
        dump_log_file();
        return ret;
    }
    mt_mcu_fw_log_2_host(mt, 0);

    ret = mt_mlme_scan_start(mt);
    brcm_log("mt: selftest scan=%d aps=%d\n", ret, mt->n_aps);
    dump_aps();

    config_init(NULL);
    if (config_get_ssid(0)) {
        const char *ssid = config_get_ssid(0);
        const char *cred = config_get_pmk(0);
        if (!cred)
            cred = config_get_passwd(0);
        brcm_log("mt: connect test ssid=%s\n", ssid);
        ret = mt_mlme_connect(mt, ssid, cred);
        brcm_log("mt: selftest connect=%d state=%d\n", ret, (int)mt->state);
        if (mt->state == MT_STATE_CONNECTED) {
            int i;
            for (i = 0; i < 1000; i++) {
                mt_mcu_poll_events(mt);
                mt_data_poll(mt);
                usleep(1000);
            }
            brcm_log("mt: post-connect rx_pending=%d\n", mt_data_rx_pending());
        }
    }
    idx = 0;
    (void)idx;
    dump_log_file();
    mt_wfsys_reset(mt);
    return 0;
}

int main(int argc, char **argv)
{
    vdevice_t dev;
    const char *mnt_point;
    int i;

    log_init();
    if (argc > 1 && strcmp(argv[1], "--selftest") == 0)
        return selftest();

    mnt_point = argc > 1 ? argv[1] : "/dev/wl0";
    if (argc > 2) {
        log_path = argv[2];
        brcm_log_set_file(log_path);
    }
    /* Hardware bring-up must finish before the IPC service goes ready;
     * otherwise ipcserv launches netd before /dev/wl0 has a MAC. */
    {
        int br = wlan_bringup();
        if (br != 0)
            init_error = br;
    }
    memset(&dev, 0, sizeof(dev));
    strcpy(dev.desc, "wlan");
    dev.mounted = net_mounted;
    dev.read = net_read;
    dev.write = net_write;
    dev.dev_cntl = net_dcntl;
    dev.check_poll_events = net_check_poll_events;
    dev.cmd = net_dev_cmd;
    device_run(&dev, mnt_point, FS_TYPE_CHAR, 0666, false);
    for (i = 0; i < 1; i++) { }
    return 0;
}
