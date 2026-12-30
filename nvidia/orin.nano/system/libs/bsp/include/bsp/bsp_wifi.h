#ifndef ORIN_BSP_WIFI_H
#define ORIN_BSP_WIFI_H

#include <stdint.h>

/*
 * RTL8822CE (Realtek 802.11ac PCIe softmac, M.2 Key-E on PCIe C1).
 *
 * Bring-up stages implemented here:
 *   1. PCIe attach (cold-own C1, or inherit a link another process trained),
 *      BAR2 window, 8/16/32-bit accessors, DBI/MDIO indirect busses, chip
 *      identification, the 8822C MAC power sequence and the EFUSE dump
 *      (permanent MAC and board options).
 *   2. firmware download over the reserved-page TXBD path plus on-chip DDMA.
 * Not here yet: the HDMA TX/RX rings, scan and the WPA2/MLME data path.
 *
 * Register offsets, bit positions and sequences follow the upstream rtw88
 * driver (drivers/net/wireless/realtek/rtw88: pci.c, mac.c, efuse.c, tx.c,
 * rtw8822c.c) for the RTL8822C/PCIe variant, adapted to a polled user-space
 * driver.
 */

#define BSP_WIFI_EFUSE_PHYS  512u
#define BSP_WIFI_EFUSE_LOG   768u

/* Capability bits the firmware reports through the C2HEVT mailbox. */
typedef struct {
	uint8_t hci;      /* interface type the vendor blob was built for */
	uint8_t bw;       /* supported bandwidth code */
	uint8_t nss;      /* spatial streams */
	uint8_t ant_num;  /* antenna count */
	uint8_t ptcl;     /* protocol capability */
} bsp_wifi_hwcap_t;

typedef struct {
	/* PCIe endpoint identity + register window */
	uint16_t vendor, device;
	uint8_t  bus, dev;
	uint64_t bar_phys;
	uint32_t bar_size;
	uint32_t link_speed, link_width;
	int      inherited;      /* firmware link state was reused */

	/* chip identification */
	uint32_t sys_cfg1;       /* REG_SYS_CFG1 */
	uint8_t  cut_version;    /* 0=A .. 6=G */
	uint8_t  rf_path_num;

	/* bring-up results */
	int      powered;        /* MAC power-on sequence completed */
	int      mac_ready;      /* FIFO/H2C/WMAC initialised, RX path live */
	int      phy_ready;      /* BB/AGC/RF tables applied */
	int      linked;         /* port 0 joined a BSS */
	int      efuse_loaded;   /* physical dump + logical map valid */
	uint32_t efuse_stop_phys;/* physical offset where the decode stopped */
	uint32_t efuse_log_high; /* highest logical byte the decode filled */
	uint32_t cr_after;       /* REG_CR after power-on (0xea = active) */
	uint16_t mcufw;          /* REG_MCUFW_CTRL */
	uint8_t  mac[6];
	uint8_t  rfe_option;
	uint8_t  crystal_cap;
	uint8_t  channel_plan;
	uint8_t  bt_setting;
	uint8_t  thermal[2];
	uint8_t  channel;        /* current 2G channel, 0 = never set */
	uint8_t  bandwidth;      /* 0=20, 1=40, 2=80 MHz */

	/* firmware download result */
	int      fw_loaded;      /* REG_MCUFW_CTRL reported the CPU ready */
	uint16_t fw_ver;
	uint8_t  fw_subver;
	uint8_t  fw_subindex;
	uint32_t fw_feature;
	bsp_wifi_hwcap_t hw;   /* C2HEVT hardware capability report */
	int      hw_ok;

	uint8_t  efuse_phys[BSP_WIFI_EFUSE_PHYS];
	uint8_t  efuse_log[BSP_WIFI_EFUSE_LOG];
} bsp_wifi_t;

/* Skip the firmware-inherited controller state and cold-own C1 instead. */
#define BSP_WIFI_OWN_COLD  0x1u
/* Only map the BAR: no power sequence, no EFUSE access. */
#define BSP_WIFI_ID_ONLY   0x2u

/* Singleton device instance (one Key-E slot on this board). */
bsp_wifi_t* bsp_wifi_dev(void);

/* PCIe attach + BAR2 mapping + chip identification.  0 on success. */
int bsp_wifi_attach(unsigned flags);
void bsp_wifi_detach(void);

/* MAC power-on / power-off (card_enable_flow / card_disable_flow 8822c). */
int bsp_wifi_power_on(void);
void bsp_wifi_power_off(void);

/* EFUSE physical dump, logical decode and the 8822CE field extraction
 * (permanent MAC, RFE option, crystal cap, channel plan, thermal meters). */
int bsp_wifi_efuse_load(void);

/* One byte read straight from the efuse controller (no dump involved); used
 * to cross-check the bulk dump against a single-address access. */
int bsp_wifi_efuse_read8(uint16_t addr, uint8_t* out);

/* Firmware image for the 8822C (linux-firmware rtw88/rtw8822c_fw.bin). */
#define BSP_WIFI_FW_PATH "/usr/lib/firmware/rtw88/rtw8822c_fw.bin"

/* Download a firmware image through the reserved-page TX path and the
 * on-chip DDMA engine, then wait for the CPU to report it ready. */
int bsp_wifi_fw_download(const uint8_t* data, uint32_t size);
int bsp_wifi_fw_load_file(const char* path);

/* Ask the running firmware for its hardware capability report (C2HEVT
 * mailbox).  Needs a loaded firmware image; no DMA rings involved.
 * The result is cached in bsp_wifi_dev(); out may be NULL. */
int bsp_wifi_hw_features(bsp_wifi_hwcap_t* out);

/* Arm the request. It has to be pending before the firmware is downloaded,
 * because the CPU answers while it boots. */
void bsp_wifi_hw_request(void);

/* FIFO partition + H2C queue + 8822C WMAC setup.  Allocates the DMA rings on
 * first use; this is what enables the MAC TX/RX paths, so RX needs it. */
int bsp_wifi_mac_init(void);

/* RX callback: a frame body (after the RX descriptor, driver-info and shift),
 * its length, whether the MAC marked it as a C2H message, and the approximate
 * per-frame RSSI in dBm taken from the PHY status page. */
typedef void (*bsp_wifi_rx_cb)(void* ctx, const uint8_t* pkt, uint32_t len,
		int is_c2h, int8_t rssi);

/* Drain the MPDU ring; returns the number of entries consumed. */
uint32_t bsp_wifi_rx_poll(bsp_wifi_rx_cb cb, void* ctx, uint32_t budget);
void bsp_wifi_rx_stats(uint32_t* c2h, uint32_t* data, uint32_t* err,
		uint32_t* tagerr, uint32_t* pending);

/* Load the BB/AGC/RF-radio/RFK register tables (flattened offline for this
 * cut/interface/RFE) and bring up the BB+RF domains.  Until this runs the
 * radio cannot receive. */
int bsp_wifi_phy_init(void);
uint32_t bsp_wifi_read_rf(uint8_t path, uint32_t addr, uint32_t mask);

/* Tune to a 2.4GHz channel (1..14) and lock the synthesizer.  bw: 0=20,
 * 1=40, 2=80 MHz.  The 5GHz branch is not implemented yet. */
int bsp_wifi_set_channel(uint8_t channel, uint8_t bw);

/* Program port 0's MAC address (the source address of our management frames)
 * and send one management frame on the MGMT queue, waiting for the hardware
 * to take the descriptor. */
int bsp_wifi_set_mac(const uint8_t mac[6]);
int bsp_wifi_do_iqk(void);
void bsp_wifi_set_promisc(int on);
/* Join state of port 0: BSSID, association id and net type (0 none, 2 STA
 * linked) - the values rtw_vif_port_config() writes after association. */
int bsp_wifi_link(const uint8_t bssid[6], uint16_t aid, uint8_t net_type);
int bsp_wifi_set_bssid(const uint8_t bssid[6]);
int bsp_wifi_tx_mgmt(const uint8_t* frame, uint32_t len);
int bsp_wifi_install_key(int group, int keyidx, const uint8_t key[16],
		const uint8_t addr[6]);
int bsp_wifi_tx_data(const uint8_t* frame, uint32_t len, uint8_t sec_type);
int bsp_wifi_tx_data_writable(void);
void bsp_wifi_write_rf(uint8_t path, uint32_t addr, uint32_t mask, uint32_t data);

/* Send the general-info and phydm H2C commands the firmware expects after it
 * starts, and wait until the CPU has consumed both. */
int bsp_wifi_send_h2c_info(void);

/* Register access against the mapped BAR (device memory, non-cacheable). */
uint8_t  bsp_wifi_rb(uint32_t off);
uint16_t bsp_wifi_rw(uint32_t off);
uint32_t bsp_wifi_rl(uint32_t off);
void bsp_wifi_wb(uint32_t off, uint8_t v);
void bsp_wifi_ww(uint32_t off, uint16_t v);
void bsp_wifi_wl(uint32_t off, uint32_t v);
void bsp_wifi_wb_set(uint32_t off, uint8_t set);
void bsp_wifi_wb_clr(uint32_t off, uint8_t clr);
void bsp_wifi_wl_set(uint32_t off, uint32_t set);
void bsp_wifi_wl_clr(uint32_t off, uint32_t clr);
void bsp_wifi_wl_mask(uint32_t off, uint32_t mask, uint32_t val);
void bsp_wifi_ww_mask(uint32_t off, uint16_t mask, uint16_t val);

/* Endpoint-internal indirect busses (used by the PCIe link tuning and,
 * later, by the BB/RF table loading). */
int bsp_wifi_dbi_read8(uint16_t addr, uint8_t* out);
int bsp_wifi_dbi_write8(uint16_t addr, uint8_t v);
int bsp_wifi_mdio_write(uint16_t addr, uint16_t v, int g1);

/* One-line state report for klog / the probe CLI. */
void bsp_wifi_report(char* buf, uint32_t size);

/* /dev/wl0 dev_cntl commands (wland). */
#define ORIN_WL_CMD_GET_INFO  0x574C0001   /* out: bsp_wifi_t */
#define ORIN_WL_CMD_GET_MAC   0x574C0002   /* out: 6-byte MAC */
#define ORIN_WL_CMD_READ_REG  0x574C0003   /* in: offset, out: u32 */

#endif
