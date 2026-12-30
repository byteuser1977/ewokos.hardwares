/*
 * MT7925 (MediaTek Wi-Fi 7, PCIe 14c3:0717) EwokOS userspace driver.
 *
 * Register layouts, DMA ring/descriptor formats and MCU command encodings
 * are condensed from the Linux mt76/mt7925 driver (mt7925, mt792x, mt76).
 * All hardware progress is observed by polling shared-memory ring indices;
 * DMA buffers come from EwokOS dma_alloc() (uncached, physically contiguous).
 */
#ifndef __MT7925_H__
#define __MT7925_H__

#include <types.h>
#include <stdbool.h>
#include <ewoksys/dma.h>

#include "utils/log.h"

#define MT_VENDOR              0x14c3
#define MT_DEVICE_7925         0x0717

#define MT_BAR_VA              0x8201600000ULL
#define MT_BAR_SIZE            0x200000u

/* packed-field helpers (mask is a compile-time constant) */
#define MT_FG(mask, v)         (((v) & (mask)) >> __builtin_ctz((mask)))
#define MT_FP(mask, v)         ((((u32)(v)) << __builtin_ctz((mask))) & (mask))

/* ---------------- register address space (device view) ---------------- */

#define MT_HW_CHIPID           0x70010200u
#define MT_HW_REV              0x70010204u
#define MT_HW_EMI_CTL          0x18011100u
#define MT_CONN_ON_LPCTL       0x7c060010u
#define MT_CONN_ON_MISC        0x7c0600f0u
#define MT_WFSYS_SW_RST        0x7c000140u

#define MT_WFDMA0_BASE         0xd4000u
#define MT_WFDMA0(ofs)         (MT_WFDMA0_BASE + (ofs))
#define MT_WFDMA0_RST          MT_WFDMA0(0x100)
#define MT_WFDMA0_HOST_INT_STA MT_WFDMA0(0x200)
#define MT7925_INT_TX_ALL  (GENMASK(18, 4) | BIT(25) | BIT(26) | BIT(27))
#define MT7925_INT_RX_ALL  (BIT(0) | BIT(2))
#define MT7925_INT_MCU_CMD BIT(29)
#define MT_WFDMA0_HOST_INT_ENA MT_WFDMA0(0x204)
#define MT_WFDMA0_GLO_CFG      MT_WFDMA0(0x208)
#define MT_WFDMA0_RST_DTX_PTR  MT_WFDMA0(0x20c)
#define MT_WFDMA0_RST_DRX_PTR  MT_WFDMA0(0x280)
#define MT_WFDMA0_INT_RX_PRI   MT_WFDMA0(0x298)
#define MT_WFDMA0_INT_TX_PRI   MT_WFDMA0(0x29c)
#define MT_WFDMA0_GLO_CFG_EXT0 MT_WFDMA0(0x2b0)
#define MT_WFDMA0_PRI_DLY_INT_CFG0 MT_WFDMA0(0x2f0)
#define MT_WFDMA0_TX_RING_BASE MT_WFDMA0(0x300)
#define MT_WFDMA0_RX_RING_BASE MT_WFDMA0(0x500)
#define MT_WFDMA0_TX_RING_EXT(n) MT_WFDMA0(0x600 + (u32)(n) * 4)
#define MT_WFDMA0_RX_RING_EXT(n) MT_WFDMA0(0x680 + (u32)(n) * 4)
#define MT_MCU_CMD             MT_WFDMA0(0x1f0)
#define MT_MCU2HOST_SW_INT_ENA MT_WFDMA0(0x1f4)

#define MT_WFDMA_DUMMY_CR      0x54000120u
#define MT_DMASHDL_SW_CONTROL  0x7c026004u
#define MT_UWFDMA0_GLO_CFG_EXT1 0x7c0242b4u
#define MT_PCIE_MAC_INT_ENABLE 0x10188u
#define MT_PCIE_MAC_PM         0x10194u

/* GLO_CFG bits */
#define MT_WFDMA_CFG_TX_DMA_EN      BIT(0)
#define MT_WFDMA_CFG_TX_DMA_BUSY    BIT(1)
#define MT_WFDMA_CFG_RX_DMA_EN      BIT(2)
#define MT_WFDMA_CFG_RX_DMA_BUSY    BIT(3)
#define MT_WFDMA_CFG_DMA_SIZE_3     (BIT(4) | BIT(5))
#define MT_WFDMA_CFG_TX_WB_DDONE    BIT(6)
#define MT_WFDMA_CFG_FIFO_DIS_CHECK BIT(11)
#define MT_WFDMA_CFG_FIFO_LE        BIT(12)
#define MT_WFDMA_CFG_RX_WB_DDONE    BIT(13)
#define MT_WFDMA_CFG_DISP_CHAIN     BIT(15)
#define MT_WFDMA_CFG_OMIT_RX_PFET2  BIT(21)
#define MT_WFDMA_CFG_OMIT_RX_INFO   BIT(27)
#define MT_WFDMA_CFG_OMIT_TX_INFO   BIT(28)
#define MT_WFDMA_CFG_CLK_GAT_DIS    BIT(30)

/* MAC init registers */
#define MT_MDP_BASE            0x820cc800u
#define MT_MDP_DCR0            (MT_MDP_BASE + 0x000)
#define MT_MDP_DCR1            (MT_MDP_BASE + 0x004)
#define MT_MDP_DCR0_DAMSDU_EN  BIT(15)

#define MT_WF_TMAC_BASE(b)     ((b) ? 0x820f4000u : 0x820e4000u)
#define MT_TMAC_CTCR0(b)       (MT_WF_TMAC_BASE(b) + 0x0f4)
#define MT_WF_RMAC_BASE(b)     ((b) ? 0x820f5000u : 0x820e5000u)
#define MT_WF_RMAC_MIB_TIME0(b) (MT_WF_RMAC_BASE(b) + 0x3c4)
#define MT_WF_RMAC_MIB_AIRTIME0(b) (MT_WF_RMAC_BASE(b) + 0x380)
#define MT_MIB_SCR1(b)         (((b) ? 0x820fd000u : 0x820ed000u) + 0x004)
#define MT_WF_DMA_BASE(b)      ((b) ? 0x820f7000u : 0x820e7000u)
#define MT_DMA_DCR0(b)         (MT_WF_DMA_BASE(b) + 0x000)
#define MT_WTBLOFF_TOP_RSCR(b) (((b) ? 0x820f9000u : 0x820e9000u) + 0x008)

#define MT_WTBLON_TOP_BASE     0x820d4000u
#define MT_WTBLON_TOP(ofs)     (MT_WTBLON_TOP_BASE + (ofs))
#define MT7925_WTBLON_TOP_WDUCR MT_WTBLON_TOP(0x370)
#define MT7925_WTBL_UPDATE     MT_WTBLON_TOP(0x380)
#define MT_WTBL_ITCR           MT_WTBLON_TOP(0x3b0)
#define MT_WTBL_ITDR0          MT_WTBLON_TOP(0x3b8)
#define MT_WTBL_ITDR1          MT_WTBLON_TOP(0x3bc)
#define MT_WTBL_UPDATE_WLAN_IDX GENMASK(11, 0)
#define MT_WTBL_UPDATE_ADM_COUNT_CLEAR BIT(14)
#define MT_WTBL_UPDATE_BUSY    BIT(31)
#define MT_WTBL_ITCR_WR        BIT(16)
#define MT_WTBL_ITCR_EXEC      BIT(31)
#define MT_WTBL_SPE_IDX_SEL    BIT(6)

/* ---------------- MCU / WFDMA rings ---------------- */

#define MT_RING_SIZE           0x10u

#define MT7925_TX_RING_SIZE        2048
#define MT7925_TX_MCU_RING_SIZE    256
#define MT7925_TX_FWDL_RING_SIZE   128
#define MT7925_RX_RING_SIZE        1536
#define MT7925_RX_MCU_RING_SIZE    512
#define MT_RX_BUF_SIZE             2048

#define MT7925_TXQ_BAND0       0
#define MT7925_TXQ_MCU_WM      15
#define MT7925_TXQ_FWDL        16
#define MT7925_RXQ_MCU_WM      0
#define MT7925_RXQ_BAND0       2

#define MT_TX_SLOTS            512
#define MT_TXWI_SIZE           64      /* MT_TXD_SIZE 32 + mt76_connac_hw_txp 32 */
#define MT_TX_SLOT_FRAME_SIZE  2048
#define MT_MCU_BUF_SIZE        4096

/* DMA descriptor (struct mt76_desc) */
struct mt_desc {
    u32 buf0;
    u32 ctrl;
    u32 buf1;
    u32 info;
} __packed __aligned(4);

#define MT_DMA_CTL_SD_LEN0     GENMASK(29, 16)
#define MT_DMA_CTL_LAST_SEC0   BIT(30)
#define MT_DMA_CTL_DMA_DONE    BIT(31)

/* ---------------- MCU message headers ---------------- */

#define MCU_PKT_ID             0xa0

/* command encoding (mt76_connac_mcu.h) */
#define __MCU_CMD_FIELD_ID     GENMASK(7, 0)
#define __MCU_CMD_FIELD_EXT_ID GENMASK(15, 8)
#define __MCU_CMD_FIELD_QUERY  BIT(16)
#define __MCU_CMD_FIELD_UNI    BIT(17)
#define __MCU_CMD_FIELD_CE     BIT(18)
#define __MCU_CMD_FIELD_WA     BIT(19)
#define __MCU_CMD_FIELD_WM     BIT(20)

#define MCU_CMD_ID(_t)         ((u32)(_t) & 0xffu)
#define MCU_CMD(_t)            MCU_CMD_ID(_t)
#define MCU_UNI_CMD(_t)        (__MCU_CMD_FIELD_UNI | MCU_CMD_ID(_t))
#define MCU_WM_UNI_CMD(_t)     (MCU_UNI_CMD(_t) | __MCU_CMD_FIELD_WM)
#define MCU_WM_UNI_CMD_QUERY(_t) (MCU_WM_UNI_CMD(_t) | __MCU_CMD_FIELD_QUERY)

/* command ids */
#define MCU_CMD_TARGET_ADDRESS_LEN_REQ 0x01
#define MCU_CMD_FW_START_REQ           0x02
#define MCU_CMD_NIC_POWER_CTRL         0x04
#define MCU_CMD_PATCH_START_REQ        0x05
#define MCU_CMD_PATCH_FINISH_REQ       0x07
#define MCU_CMD_PATCH_SEM_CONTROL      0x10
#define MCU_CMD_FW_SCATTER             0xee

#define MCU_UNI_CMD_DEV_INFO_UPDATE    0x01
#define MCU_UNI_CMD_BSS_INFO_UPDATE    0x02
#define MCU_UNI_CMD_STA_REC_UPDATE     0x03
#define MCU_UNI_CMD_EDCA_UPDATE        0x04
#define MCU_UNI_CMD_BAND_CONFIG        0x08
#define MCU_UNI_CMD_WSYS_CONFIG        0x0b
#define MCU_UNI_CMD_REG_ACCESS         0x0d
#define MCU_UNI_CMD_CHIP_CONFIG        0x0e
#define MCU_UNI_CMD_SET_DOMAIN_INFO    0x15
#define MCU_UNI_CMD_SCAN_REQ           0x16
#define MCU_UNI_CMD_ROC                0x27
#define MCU_UNI_CMD_EFUSE_CTRL         0x2d
#define MCU_UNI_CMD_SET_POWER_LIMIT    0x2c
#define MCU_UNI_CMD_THERMAL            0x35
#define MCU_UNI_CMD_RSSI_MONITOR       0x41

/* tx descriptor type / formats */
#define MT_TX_TYPE_CMD         2
#define MT_TX_MCU_PORT_RX_Q0   0x20
#define MT_TX_PORT_IDX_MCU     1

#define MT_HDR_FORMAT_802_3    0
#define MT_HDR_FORMAT_CMD      1
#define MT_HDR_FORMAT_802_11   2

#define MT_TXD0_Q_IDX          GENMASK(31, 25)
#define MT_TXD0_PKT_FMT        GENMASK(24, 23)
#define MT_TXD0_TX_BYTES       GENMASK(15, 0)
#define MT_TXD1_FIXED_RATE     BIT(31)
#define MT_TXD1_OWN_MAC        GENMASK(30, 25)
#define MT_TXD1_TID            GENMASK(24, 21)
#define MT_TXD1_ETH_802_3      BIT(20)
#define MT_TXD1_HDR_INFO       GENMASK(20, 16)
#define MT_TXD1_HDR_FORMAT     GENMASK(15, 14)
#define MT_TXD1_TGID           GENMASK(13, 12)
#define MT_TXD1_WLAN_IDX       GENMASK(11, 0)
#define MT_TXD2_FRAME_TYPE     GENMASK(5, 4)
#define MT_TXD2_SUB_TYPE       GENMASK(3, 0)
#define MT_TXD3_REM_TX_COUNT   GENMASK(15, 11)
#define MT_TXD3_HW_AMSDU       BIT(5)
#define MT_TXD3_BCM            BIT(4)
#define MT_TXD3_PROTECT_FRAME  BIT(1)
#define MT_TXD3_NO_ACK         BIT(0)
#define MT_TXD5_TX_STATUS_HOST BIT(10)
#define MT_TXD5_PID            GENMASK(7, 0)
#define MT_TXD6_TX_RATE        GENMASK(21, 16)
#define MT_TXD6_MSDU_CNT       GENMASK(9, 4)
#define MT_TXD6_DIS_MAT        BIT(3)
#define MT_TXD6_DAS            BIT(2)
#define MT_TXD7_TXD_LEN        GENMASK(31, 30)
#define MT_TXD7_HW_AMSDU       BIT(30)

#define MT_TX_RATE_MODE        GENMASK(9, 6)
#define MT_TX_RATE_IDX         GENMASK(5, 0)

/* MCU command txd (legacy non-UNI), 64 bytes */
struct mt_mcu_txd {
    u32 txd[8];
    u16 len;
    u16 pq_id;
    u8 cid;
    u8 pkt_type;
    u8 set_query;
    u8 seq;
    u8 uc_d2b0_rev;
    u8 ext_cid;
    u8 s2d_index;
    u8 ext_cid_ack;
    u32 rsv[5];
} __packed __aligned(4);

/* MCU unified command txd, 48 bytes */
struct mt_mcu_uni_txd {
    u32 txd[8];
    u16 len;
    u16 cid;
    u8 rsv;
    u8 pkt_type;
    u8 frag_n;
    u8 seq;
    u16 checksum;
    u8 s2d_index;
    u8 option;
    u8 rsv1[4];
} __packed __aligned(4);

/* MCU response / event header (mt7925_mcu_rxd) */
struct mt_mcu_rxd {
    u32 rxd[8];
    u16 len;
    u16 pkt_type_id;
    u8 eid;
    u8 seq;
    u8 option;
    u8 rsv;
    u8 ext_eid;
    u8 rsv1[2];
    u8 s2d_index;
    u8 tlv[];
} __packed;

#define MCU_UNI_CMD_UNSOLICITED_EVENT BIT(2)
#define MCU_UNI_EVENT_SCAN_DONE       0x0e
#define MCU_UNI_EVENT_BSS_BEACON_LOSS 0x0c
#define MCU_UNI_EVENT_FW_LOG_2_HOST   0x04
#define MCU_UNI_EVENT_HIF_CTRL        0x03
#define MCU_UNI_EVENT_COREDUMP        0x0a

#define MCU_Q_QUERY            0
#define MCU_Q_SET              1
#define MCU_Q_NA               3

#define MCU_S2D_H2N            0
#define MCU_S2D_H2C            2

/* patch / ram firmware download */
#define DL_MODE_ENCRYPT        BIT(0)
#define DL_MODE_KEY_IDX        GENMASK(2, 1)
#define DL_MODE_RESET_SEC_IV   BIT(3)
#define DL_MODE_NEED_RSP       BIT(31)
#define FW_START_OVERRIDE      BIT(0)
#define FW_FEATURE_SET_ENCRYPT BIT(0)
#define FW_FEATURE_SET_KEY_IDX GENMASK(2, 1)
#define FW_FEATURE_OVERRIDE_ADDR BIT(5)
#define FW_FEATURE_NON_DL      BIT(6)

struct mt_patch_hdr {
    char build_date[16];
    char platform[4];
    u32 hw_sw_ver;
    u32 patch_ver;
    u16 checksum;
    u16 rsv;
    struct {
        u32 patch_ver;
        u32 subsys;
        u32 feature;
        u32 n_region;
        u32 crc;
        u32 rsv[11];
    } desc;
} __packed;

struct mt_patch_sec {
    u32 type;
    u32 offs;
    u32 size;
    union {
        u32 spec[13];
        struct {
            u32 addr;
            u32 len;
            u32 sec_key_idx;
            u32 align_len;
            u32 rsv[9];
        } info;
    };
} __packed;

struct mt_fw_trailer {
    u8 chip_id;
    u8 eco_code;
    u8 n_region;
    u8 format_ver;
    u8 format_flag;
    u8 rsv[2];
    char fw_ver[10];
    char build_date[15];
    u32 crc;
} __packed;

struct mt_fw_region {
    u32 decomp_crc;
    u32 decomp_len;
    u32 decomp_blk_sz;
    u8 rsv[4];
    u32 addr;
    u32 len;
    u8 feature_set;
    u8 type;
    u8 rsv1[14];
} __packed;

/* ---------------- device state ---------------- */

struct mt_ring {
    volatile struct mt_desc *desc;
    ewokos_addr_t desc_pa;
    u8 *bufs;               /* rx: per-desc buffers; tx data: slot frame pool base */
    ewokos_addr_t bufs_pa;
    u32 ndesc;
    u32 ring_addr;          /* device address of ring regs */
    u32 head;
    u32 tail;
    u32 queued;
    u32 buf_size;
};

enum mt_state {
    MT_STATE_DOWN = 0,
    MT_STATE_FW_LOADED,
    MT_STATE_SCANNING,
    MT_STATE_AUTH,
    MT_STATE_ASSOC,
    MT_STATE_EAPOL,
    MT_STATE_CONNECTED,
};

struct mt_ap_info {
    u8 bssid[6];
    u8 channel;
    u8 band;                    /* 0 = 2.4G, 1 = 5G */
    s8 rssi;
    u16 capab;
    u16 bi;                     /* beacon interval (TU) */
    u8 dtim_period;
    u8 ssid[33];
    u8 ssid_len;
    bool has_rsn;
    u8 rsn_akm;
    u8 rsn_pairwise;
    u8 rsn_ie[66];
    u8 rsn_ie_len;
    bool ht_supported, vht_supported, he_supported;
    u16 ht_cap;
    u8 ht_mcs[10];
    u8 ht_ampdu_factor, ht_ampdu_density;
    u32 vht_cap;
    u16 vht_rx_mcs_map, vht_tx_mcs_map;
    u8 he_mac_cap[6];
    u8 he_phy_cap[11];
    u16 he_mcs_80, he_mcs_160, he_mcs_80p80;
    u16 supp_rates;             /* per-band rate bitmap (mt76_rates indexing) */
    u16 basic_rates;
    u8 bw;                      /* CMD_CBW_* */
    u8 center_chan;
};

#define MT_MAX_APS 32

struct mt_scan_sec {
    bool privacy, has_rsn, has_wpa;
    bool has_psk;
    u8 pairwise, akm;
};

struct mt_dev {
    u8 bus, slot, fn;
    volatile u8 *mmio;
    u64 bar;
    u32 chip_id;
    u32 hw_rev;
    u8 mac[6];
    bool has_2g, has_5g;
    u8 antenna_mask;
    u64 chip_cap;
    u16 eml_cap;

    struct mt_ring tx_data;
    struct mt_ring tx_mcu;
    struct mt_ring tx_fwdl;
    struct mt_ring rx_mcu;
    struct mt_ring rx_data;

    u8 *txwi_pool;
    ewokos_addr_t txwi_pool_pa;
    u8 *frame_pool;
    ewokos_addr_t frame_pool_pa;
    u8 tx_slot_busy[MT_TX_SLOTS];
    u16 slot_of_desc[MT7925_TX_RING_SIZE];

    u8 *mcu_tx_buf;
    ewokos_addr_t mcu_tx_pa;
    u8 *fwdl_buf;
    ewokos_addr_t fwdl_pa;

    u8 mcu_seq;
    bool mcu_wait;
    u8 mcu_wait_seq;
    u32 mcu_wait_cmd;
    int mcu_status;
    u32 mcu_last_cid;
    u8 *mcu_rsp;
    u32 mcu_rsp_len;
    u32 mcu_rsp_cap;
    bool mcu_rsp_done;
    bool scan_done;
    bool auth_ok, assoc_ok, conn_fail;
    bool roc_grant;
    u8 roc_token;

    enum mt_state state;
    bool hw_started;
    bool bss_info_enabled;
    bool cipher_set;
    bool ps_off;
    u8 bss_idx, omac_idx, band_idx, wmm_idx;
    u16 bss_wcid, sta_wcid;
    u16 aid;
    struct mt_ap_info cur_ap;
    struct mt_ap_info aps[MT_MAX_APS];
    int n_aps;

    /* WPA2-PSK / CCMP supplicant state */
    u8 pmk[32];
    u8 ptk[64];
    u8 gtk[16];
    u8 anonce[32], snonce[32];
    u8 replay_ctr[8];
    int eapol_msg;
    bool have_ptk, have_gtk, pairwise_key_set;
    u8 gtk_id;
    u16 mgmt_seq;
    u16 data_seq;
    int last_error;

    volatile u32 rx_seq;
    /* async dev.cmd worker slots */
    int pending_cmd;
    char cmd_ssid[33];
    char cmd_pass[65];
    int cmd_result;
};

extern struct mt_dev *mt;

/* reg.c */
u32 mt_rr(struct mt_dev *d, u32 addr);
void mt_wr(struct mt_dev *d, u32 addr, u32 val);
u32 mt_rmw(struct mt_dev *d, u32 addr, u32 mask, u32 val);
int mt_poll(struct mt_dev *d, u32 addr, u32 mask, u32 expected, int ms);

/* dma.c */
int mt_dma_alloc_rings(struct mt_dev *d);
int mt_ring_send_raw(struct mt_dev *d, struct mt_ring *r, u32 pa, u32 len,
                     bool wait_idle);
void mt_rx_reap(struct mt_dev *d, struct mt_ring *r, int budget,
                void (*cb)(struct mt_dev *, const u8 *, u32));
int mt_tx_slot_get(struct mt_dev *d, u8 **txwi, ewokos_addr_t *txwi_pa,
                   u8 **frame, ewokos_addr_t *frame_pa);
void mt_tx_slot_put(struct mt_dev *d, int slot);
int mt_tx_slot_kick(struct mt_dev *d, int slot);
void mt_tx_reap(struct mt_dev *d);

/* mcu.c */
int mt_fw_own(struct mt_dev *d);
int mt_wfsys_reset(struct mt_dev *d);
int mt_drv_own(struct mt_dev *d);
int mt_mcu_send(struct mt_dev *d, u32 cmd, const void *data, u32 len, bool wait);
int mt_mcu_send_uni(struct mt_dev *d, u32 cmd, const void *data, u32 len, bool wait);
int mt_mcu_wait_rsp(struct mt_dev *d, int timeout_ms);
void mt_mcu_rx_packet(struct mt_dev *d, const u8 *pkt, u32 len);
int mt_mcu_fw_scatter(struct mt_dev *d, const void *data, u32 len);
int mt_mcu_init_hw(struct mt_dev *d);
int mt_mcu_get_nic_cap(struct mt_dev *d);
int mt_mcu_set_eeprom(struct mt_dev *d);
int mt_mcu_fw_log_2_host(struct mt_dev *d, u8 ctrl);
int mt_mcu_set_deep_sleep(struct mt_dev *d, bool enable);
int mt_mcu_set_channel_domain(struct mt_dev *d);
int mt_mcu_set_rts_thresh(struct mt_dev *d, u32 val);
int mt_mcu_set_rxfilter(struct mt_dev *d, u32 fif, u8 bit_op, u32 bit_map);
int mt_mcu_hw_scan(struct mt_dev *d);
int mt_mcu_hw_scan_ssid(struct mt_dev *d, const char *ssid);
int mt_mcu_set_chctx(struct mt_dev *d);
int mt_mcu_dev_add(struct mt_dev *d);
int mt_mcu_bss_info(struct mt_dev *d, bool enable);
int mt_mcu_sta_add(struct mt_dev *d, bool assoc);
int mt_mcu_sta_remove(struct mt_dev *d);
int mt_mcu_sta_key(struct mt_dev *d, bool add, u8 key_id, const u8 *key,
                   u16 key_len, bool pairwise);
int mt_mcu_set_rx_ps(struct mt_dev *d, u8 ps_state);
int mt_mcu_bss_bcnft(struct mt_dev *d);
int mt_mcu_bss_pm_disable(struct mt_dev *d);
int mt_mcu_set_tx(struct mt_dev *d);
int mt_mcu_roc_acquire(struct mt_dev *d, u32 max_ms);
int mt_mcu_roc_abort(struct mt_dev *d);
void mt_mcu_poll_events(struct mt_dev *d);

/* fw.c */
int mt_fw_load_and_download(struct mt_dev *d);
int mt_fw_read_file(const char *path, u8 **out, u32 *out_len);

/* core.c */
int mt_core_probe(struct mt_dev *d);
int mt_mac_init(struct mt_dev *d);
void mt_mac_wtbl_update(struct mt_dev *d, u16 idx, u32 mask);
void mt_mac_set_fixed_rate_table(struct mt_dev *d, u8 tbl_idx, u16 rate);

/* mlme.c */
int mt_mlme_connect(struct mt_dev *d, const char *ssid, const char *pass);
int mt_mlme_connect_ap(struct mt_dev *d, int idx, const char *ssid, const char *pass);
void mt_mlme_disconnect(struct mt_dev *d);
void mt_mlme_rx_mgmt(struct mt_dev *d, const u8 *frame, u32 len, s8 rssi);
void mt_mlme_rx_eapol(struct mt_dev *d, const u8 *eapol, u32 len);
void mt_mlme_scan_result(struct mt_dev *d, const u8 *frame, u32 len, s8 rssi);
int mt_mlme_scan_start(struct mt_dev *d);
int mt_mlme_scan_start_ssid(struct mt_dev *d, const char *ssid);
int mt_mlme_find_ap(struct mt_dev *d, const char *ssid);

/* data.c */
int mt_data_init(struct mt_dev *d);
int mt_data_tx(struct mt_dev *d, const void *eth, u32 len);
void mt_data_rx_packet(struct mt_dev *d, const u8 *pkt, u32 len);
int mt_data_rx_pending(void);
int mt_data_rx_pop(u8 *buf, int size);
int mt_data_tx_mgmt(struct mt_dev *d, const u8 *frame, u32 len);
int mt_data_tx_eapol(struct mt_dev *d, const u8 *eth, u32 len);
void mt_data_poll(struct mt_dev *d);
void mt_rx_tx_free(struct mt_dev *d, const u8 *pkt, u32 len);
void mt_rx_txs(struct mt_dev *d, const u8 *pkt, u32 len);
int mt_data_tx_writable(struct mt_dev *d);

/* utils (from existing wlan utils) */
u8 *mt_hex_to_pmk(const char *s);
void mt_pbkdf2_pass(const char *pass, const u8 *ssid, u32 ssid_len, u8 pmk[32]);

#endif
