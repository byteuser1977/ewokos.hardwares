/*
 * wland - RTL8822CE WLAN device service (/dev/wl0) for the Orin Nano.
 *
 * PCIe C1 attach, MAC power sequence, EFUSE (permanent MAC), firmware
 * download, MAC init, PHY tables, 2.4/5 GHz active scan (probe requests),
 * open-system auth + association, WPA2-PSK 4-way handshake (wpa.c) and a
 * hardware-CCMP data path.  The device also implements the netd contract
 * (batched frame read/write, RX-batch/link-generation queries, poll events),
 * so `netd /dev/net1 /dev/wl0` runs DHCP over the link.
 *
 * Command surface follows the other boards' wlan service so the shared
 * xwifi/wificonf clients keep working as features land:
 *
 *   devcmd /dev/wl0 state              json: state/connected/wpa/aps/...
 *   devcmd /dev/wl0 scan               start an active scan (async)
 *   devcmd /dev/wl0 list               json array of scan results
 *   devcmd /dev/wl0 connect <ssid> [pass]   assoc + WPA2-PSK handshake
 *   devcmd /dev/wl0 info               bring-up report
 *   devcmd /dev/wl0 reg <hex>          read one MMIO register
 *   devcmd /dev/wl0 wreg <hex> <hex>   write one MMIO register
 *   devcmd /dev/wl0 rf <p> <hex> / wrf <p> <hex> <hex>   read/write RF reg
 *   devcmd /dev/wl0 efuse              dump the physical EFUSE as hex
 *
 * Not auto-started by init: the slot is owned exclusively and brought up by
 * hand from the rescue console (see system/etc/init.ramfs.rd).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>

#include <bsp/bsp_wifi.h>
#include <ewoksys/klog.h>
#include <ewoksys/proto.h>
#include <ewoksys/vdevice.h>
#include <ewoksys/vfsc.h>
#include <ewoksys/vfs.h>
#include <ewoksys/netdev.h>
#include <ewoksys/kernel_tic.h>
#include <tinyjson/tinyjson.h>

#include "wpa.h"
#include "qbuf.h"

#define WL_NODE   "/dev/wl0"
#define MAX_APS   32
#define SCAN_DWELL_US  20000       /* per poll */
#define SCAN_POLLS     8           /* 8 * 20ms = 160ms per channel */

/* 2.4 GHz 1..13 then the 5 GHz UNII channels */
static const uint8_t _scan_ch[] = {
	1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
	36, 40, 44, 48, 52, 56, 60, 64,
	100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144,
	149, 153, 157, 161, 165,
};

typedef struct {
	uint8_t  bssid[6];
	char     ssid[33];
	uint8_t  ssid_len;
	uint8_t  channel;
	int8_t   rssi;
	uint8_t  rsn;          /* RSN/WPA element present */
	uint8_t  rsn_ie[128];  /* the AP's RSN element, echoed in M2 */
	uint8_t  rsn_len;
} ap_t;

static ap_t _aps[MAX_APS];
static int _nap;
static pthread_mutex_t _ap_lock = PTHREAD_MUTEX_INITIALIZER;

static int _init_error;
static int _brought_up;
static volatile int _scanning;
static volatile int _scan_ready;

/* data path / netdev state */
static char _conn_pass[65];
static int _conn_rsn;
static uint8_t _conn_rsn_ie[128];
static int _conn_rsn_len;
static volatile int _connected;
static volatile uint32_t _link_gen;
static volatile int _data_run;
static volatile int _rx_pushed;
static queue_buffer_t* _rxq;
static queue_buffer_t* _txq;
static vdevice_t* _wdev;
static uint16_t _data_seq;
static uint64_t _tx_pn;

/* ---------------- bring-up ---------------- */

static int _setup(void) {
	_init_error = bsp_wifi_attach(0);
	if (_init_error != 0) {
		slog("orin wland: attach failed (%d), no WiFi hardware\n", _init_error);
		return _init_error;
	}
	_init_error = bsp_wifi_power_on();
	if (_init_error != 0) {
		slog("orin wland: MAC power-on failed (%d)\n", _init_error);
		return _init_error;
	}
	_init_error = bsp_wifi_efuse_load();
	if (_init_error != 0) {
		slog("orin wland: efuse load failed (%d)\n", _init_error);
		return _init_error;
	}
	bsp_wifi_hw_request();
	if (bsp_wifi_fw_load_file(NULL) != 0) {
		slog("orin wland: firmware not loaded (%s)\n", BSP_WIFI_FW_PATH);
		return -1;
	}
	if (bsp_wifi_hw_features(NULL) != 0)
		slog("orin wland: firmware did not report hw caps\n");
	if (bsp_wifi_mac_init() != 0) {
		slog("orin wland: MAC init failed, RX path inactive\n");
		return -1;
	}
	if (bsp_wifi_phy_init() != 0) {
		slog("orin wland: PHY table load failed\n");
		return -1;
	}
	if (bsp_wifi_send_h2c_info() != 0)
		slog("orin wland: general info H2C failed\n");
	if (bsp_wifi_set_mac(bsp_wifi_dev()->mac) != 0)
		slog("orin wland: port MAC write failed\n");
	_brought_up = 1;
	slog("orin wland: RTL8822CE up, mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
			bsp_wifi_dev()->mac[0], bsp_wifi_dev()->mac[1],
			bsp_wifi_dev()->mac[2], bsp_wifi_dev()->mac[3],
			bsp_wifi_dev()->mac[4], bsp_wifi_dev()->mac[5]);
	return 0;
}

/* ---------------- scan ---------------- */

static void fmt_mac(const uint8_t* m, char* out, size_t n) {
	snprintf(out, n, "%02x:%02x:%02x:%02x:%02x:%02x",
			m[0], m[1], m[2], m[3], m[4], m[5]);
}

static void _ap_add(const uint8_t* bssid, const uint8_t* ssid, uint8_t slen,
		uint8_t channel, int8_t rssi, int rsn, const uint8_t* rsn_ie,
		uint8_t rsn_len) {
	int i;

	pthread_mutex_lock(&_ap_lock);
	for (i = 0; i < _nap; i++) {
		if (memcmp(_aps[i].bssid, bssid, 6) == 0) {
			/* refresh: hidden SSIDs get filled in once a beacon
			 * carries the name, RSSI tracks the latest frame */
			if (slen != 0 && _aps[i].ssid_len == 0) {
				memcpy(_aps[i].ssid, ssid, slen);
				_aps[i].ssid[slen] = 0;
				_aps[i].ssid_len = slen;
			}
			if (channel != 0)
				_aps[i].channel = channel;
			_aps[i].rssi = rssi;
			_aps[i].rsn |= (uint8_t)(rsn != 0);
			if (rsn_len != 0 && rsn_len <= sizeof(_aps[i].rsn_ie) &&
					_aps[i].rsn_len == 0) {
				memcpy(_aps[i].rsn_ie, rsn_ie, rsn_len);
				_aps[i].rsn_len = rsn_len;
			}
			goto out;
		}
	}
	if (_nap >= MAX_APS)
		goto out;
	memcpy(_aps[_nap].bssid, bssid, 6);
	memcpy(_aps[_nap].ssid, ssid, slen);
	_aps[_nap].ssid[slen] = 0;
	_aps[_nap].ssid_len = slen;
	_aps[_nap].channel = channel;
	_aps[_nap].rssi = rssi;
	_aps[_nap].rsn = (uint8_t)(rsn != 0);
	if (rsn_ie != NULL && rsn_len != 0 &&
			rsn_len <= sizeof(_aps[_nap].rsn_ie)) {
		memcpy(_aps[_nap].rsn_ie, rsn_ie, rsn_len);
		_aps[_nap].rsn_len = rsn_len;
	}
	_nap++;
out:
	pthread_mutex_unlock(&_ap_lock);
}

/* Collect beacons and probe responses while the scan hops channels. */
static void _rx_scan(void* ctx, const uint8_t* pkt, uint32_t len, int is_c2h,
		int8_t rssi) {
	uint16_t fc;
	uint8_t type, subtype, ssid_len = 0, channel = 0;
	const uint8_t* ssid = NULL;
	const uint8_t* rsn_ie = NULL;
	uint8_t rsn_len = 0;
	int has_rsn = 0;
	uint32_t off;

	(void)ctx;
	if (is_c2h || len < 40)
		return;
	fc = (uint16_t)pkt[0] | ((uint16_t)pkt[1] << 8);
	type = (uint8_t)((fc >> 2) & 3);
	subtype = (uint8_t)((fc >> 4) & 0xf);
	if (type != 0 || (subtype != 8 && subtype != 5))
		return;

	/* beacon/probe response: elements start after 24 header + 8 timestamp
	 * + 2 interval + 2 capability = 36 */
	for (off = 36; off + 2 <= len; ) {
		uint8_t id = pkt[off], elen = pkt[off + 1];
		if (off + 2u + elen > len)
			break;
		if (id == 0 && elen <= 32) {
			ssid = pkt + off + 2;
			ssid_len = elen;
		} else if (id == 3 && elen >= 1) {
			channel = pkt[off + 2];
		} else if (id == 48 || id == 221) {
			if (id == 48) {
				has_rsn = 1;
				if (rsn_ie == NULL && elen + 2 <= sizeof(((ap_t*)0)->rsn_ie)) {
					rsn_ie = pkt + off;
					rsn_len = (uint8_t)(elen + 2);
				}
			}
		}
		off += 2u + elen;
	}
	if (ssid == NULL)
		return;
	if (channel == 0)
		channel = bsp_wifi_dev()->channel;
	/* bssid is addr2 (transmitter) for both beacon and probe response */
	_ap_add(pkt + 10, ssid, ssid_len, channel, rssi, has_rsn, rsn_ie,
			rsn_len);
}

/* Probe request: wildcard SSID, supported rates, the DS channel. */
static void _send_probe(uint8_t ch) {
	static const uint8_t rates[] = {0x82, 0x84, 0x8b, 0x96,
			0x0c, 0x12, 0x18, 0x24};
	static const uint8_t xrates[] = {0x30, 0x48, 0x60, 0x6c};
	const uint8_t* mac = bsp_wifi_dev()->mac;
	uint8_t f[64];
	uint32_t n = 0;

	memset(f, 0, sizeof(f));
	f[0] = 0x40;                      /* management / probe request */
	memset(f + 4, 0xff, 6);           /* addr1: broadcast */
	memcpy(f + 10, mac, 6);           /* addr2: us */
	memset(f + 16, 0xff, 6);          /* addr3: broadcast */
	n = 24;
	f[n++] = 0; f[n++] = 0;           /* SSID: wildcard */
	f[n++] = 1; f[n++] = sizeof(rates);
	memcpy(f + n, rates, sizeof(rates)); n += sizeof(rates);
	f[n++] = 3; f[n++] = 1; f[n++] = ch;      /* DS parameter */
	f[n++] = 50; f[n++] = sizeof(xrates);
	memcpy(f + n, xrates, sizeof(xrates)); n += sizeof(xrates);
	if (bsp_wifi_tx_mgmt(f, n) != 0)
		slog("orin wland: probe tx failed on ch %u\n", ch);
}

static void _scan_run(void) {
	int ch, i;

	_scan_ready = 0;
	_scanning = 1;
	pthread_mutex_lock(&_ap_lock);
	_nap = 0;
	pthread_mutex_unlock(&_ap_lock);

	for (ch = 0; ch < (int)(sizeof(_scan_ch) / sizeof(_scan_ch[0])); ch++) {
		if (bsp_wifi_set_channel(_scan_ch[ch], 0) != 0)
			continue;
		usleep(5000);
		_send_probe(_scan_ch[ch]);
		for (i = 0; i < SCAN_POLLS; i++) {
			bsp_wifi_rx_poll(_rx_scan, NULL, 64);
			usleep(SCAN_DWELL_US);
		}
	}
	_scanning = 0;
	_scan_ready = 1;
	slog("orin wland: scan done, %d APs\n", _nap);
}

static void* _scan_thread(void* arg) {
	(void)arg;
	_scan_run();
	return NULL;
}

static void _scan_start(void) {
	pthread_t tid;

	if (!_brought_up || _scanning)
		return;
	if (pthread_create(&tid, NULL, _scan_thread, NULL) == 0)
		pthread_detach(tid);
}

/* ---------------- connect: open-system auth + association ---------------- */

#define CONN_IDLE      0
#define CONN_AUTH      1
#define CONN_ASSOC     2
#define CONN_LINKED    3
#define CONN_FAILED   (-1)

static volatile int _conn_state;
static char _conn_msg[192];
static uint8_t _conn_bssid[6];
static uint8_t _conn_ch;
static uint16_t _conn_aid;
static char _conn_ssid[33];
static volatile int _auth_done, _assoc_done, _assoc_status;
static volatile int _conn_mgmt_seen, _conn_last_sub, _conn_probe_rsp;
static volatile int _conn_tx_fail, _conn_auth_tx;
static volatile int _conn_prsp_to_us;
static volatile int _conn_sub[16];
static volatile int _conn_c2h_cnt;

/* ---------------- 802.11 <-> ethernet + EAPOL ---------------- */

/* Locate the LLC payload of a data frame.  Returns 0 when the frame is a
 * FromDS data frame and stores the LLC start. */
static int _data_llc(const uint8_t* pkt, uint32_t len, int from_ds_only,
		const uint8_t** llc, uint32_t* llc_len, int* prot) {
	uint16_t fc;
	uint32_t hdrlen = 24;
	const uint8_t* p;
	uint32_t plen;

	if (len < 24)
		return -1;
	fc = (uint16_t)(pkt[0] | (pkt[1] << 8));
	if ((fc & 0x000c) != 0x0008)
		return -1;
	if (from_ds_only && (!(fc & 0x0200) || (fc & 0x0100)))
		return -1;
	if (fc & 0x0080)
		hdrlen += 2;                  /* QoS control */
	if (fc & 0x8000)
		hdrlen += 4;                  /* +HTC */
	if (fc & 0x0400)
		hdrlen += 4;                  /* order */
	if (len < hdrlen)
		return -1;
	p = pkt + hdrlen;
	plen = len - hdrlen;
	*prot = (fc & 0x4000) != 0;
	if (*prot && !(plen >= 3 && p[0] == 0xaa && p[1] == 0xaa && p[2] == 0x03)) {
		if (plen < 8)
			return -1;
		p += 8;                       /* CCMP header not stripped */
		plen -= 8;
	}
	if (plen < 4)
		return -1;
	plen -= 4;                            /* the RX ring keeps the 4-byte FCS */
	*llc = p;
	*llc_len = plen;
	return 0;
}

/* EAPOL frame inside an unprotected data frame, for the 4-way handshake */
static const uint8_t* _eapol_in_frame(const uint8_t* pkt, uint32_t len,
		uint32_t* elen) {
	const uint8_t* llc = NULL;
	uint32_t llc_len = 0;
	int prot = 0;

	if (_data_llc(pkt, len, 1, &llc, &llc_len, &prot) != 0 || prot)
		return NULL;
	if (llc_len < 8 || llc[0] != 0xaa || llc[1] != 0xaa || llc[2] != 0x03 ||
			llc[6] != 0x88 || llc[7] != 0x8e)
		return NULL;
	*elen = llc_len - 8;
	return llc + 8;
}

/* FromDS data frame -> ethernet frame (DA=addr1, SA=addr3) */
static int _eth_from_80211(const uint8_t* pkt, uint32_t len, uint8_t* eth) {
	const uint8_t* llc = NULL;
	uint32_t llc_len = 0;
	int prot = 0;
	uint32_t plen;

	if (_data_llc(pkt, len, 1, &llc, &llc_len, &prot) != 0)
		return -1;
	if (llc_len < 8 || llc[0] != 0xaa || llc[1] != 0xaa || llc[2] != 0x03)
		return -1;
	plen = llc_len - 8;
	if (plen > 1500)
		return -1;
	memcpy(eth, pkt + 4, 6);              /* DA = addr1 */
	memcpy(eth + 6, pkt + 16, 6);         /* SA = addr3 */
	eth[12] = llc[6];
	eth[13] = llc[7];
	memcpy(eth + 14, llc + 8, plen);
	return (int)(14 + plen);
}

/* Build a QoS Data ToDS frame (LLC payload already in eth[12..]) and hand it
 * to the BE queue.  Protected frames carry the 8-byte CCMP header with the
 * next transmit PN; the MAC encrypts and appends the MIC (sec_type=3). */
static int _tx_frame_tods(const uint8_t* dst, const uint8_t* eth, uint32_t len,
		int prot) {
	const uint8_t* mac = bsp_wifi_dev()->mac;
	uint8_t f[1600];
	uint32_t n;
	uint16_t seq;

	if (len < 14 || len + 40 > sizeof(f))
		return -1;
	memset(f, 0, 24);
	seq = (uint16_t)((_data_seq++ & 0xfff) << 4);
	f[0] = 0x08;                          /* Data (subtype 0) */
	f[1] = (uint8_t)(0x01 | (prot ? 0x40 : 0));   /* ToDS [+ Protected] */
	memcpy(f + 4, dst, 6);                /* addr1 = RA = BSSID */
	memcpy(f + 10, mac, 6);               /* addr2 = TA */
	memcpy(f + 16, eth, 6);               /* addr3 = DA */
	f[22] = (uint8_t)seq;
	f[23] = (uint8_t)(seq >> 8);
	n = 24;
	if (prot) {
		uint64_t pn = ++_tx_pn;
		f[n++] = (uint8_t)(pn);
		f[n++] = (uint8_t)(pn >> 8);
		f[n++] = 0;
		f[n++] = 0x20;                    /* ExtIV, key id 0 (pairwise) */
		f[n++] = (uint8_t)(pn >> 16);
		f[n++] = (uint8_t)(pn >> 24);
		f[n++] = (uint8_t)(pn >> 32);
		f[n++] = (uint8_t)(pn >> 40);
	}
	f[n++] = 0xaa; f[n++] = 0xaa; f[n++] = 0x03;
	f[n++] = 0; f[n++] = 0; f[n++] = 0;
	f[n++] = eth[12];
	f[n++] = eth[13];
	memcpy(f + n, eth + 14, len - 14);
	n += len - 14;
	return bsp_wifi_tx_data(f, n, (uint8_t)(prot ? 3 : 0));
}

/* EAPOL frame (starts at the EAPOL header): dst is the AP's BSSID */
int wland_tx_eapol(const uint8_t* eapol, int len) {
	uint8_t eth[1600];

	if (len < 4 || len + 14 > (int)sizeof(eth))
		return -1;
	memcpy(eth, _conn_bssid, 6);
	memcpy(eth + 6, bsp_wifi_dev()->mac, 6);
	eth[12] = 0x88;
	eth[13] = 0x8e;
	memcpy(eth + 14, eapol, (size_t)len);
	return _tx_frame_tods(_conn_bssid, eth, (uint32_t)(14 + len), 0);
}

static void _conn_rx(void* ctx, const uint8_t* pkt, uint32_t len, int is_c2h,
		int8_t rssi) {
	uint16_t fc;
	uint8_t type, subtype;
	(void)ctx; (void)rssi;

	if (is_c2h)
		return;
	if (len >= 24) {
		uint16_t f0 = (uint16_t)(pkt[0] | (pkt[1] << 8));
		if ((f0 & 0x000c) == 0x0008) {           /* data: EAPOL-Key */
			uint32_t elen = 0;
			const uint8_t* e = _eapol_in_frame(pkt, len, &elen);
			if (e != NULL)
				wpa_receive(e, (int)elen);
			return;
		}
	}
	if (len < 30)
		return;
	fc = (uint16_t)pkt[0] | ((uint16_t)pkt[1] << 8);
	type = (uint8_t)((fc >> 2) & 3);
	subtype = (uint8_t)((fc >> 4) & 0xf);
	if (type != 0 || memcmp(pkt + 10, _conn_bssid, 6) != 0)
		return;                                  /* addr2 must be the AP */
	_conn_mgmt_seen++;
	_conn_last_sub = subtype;
	if (subtype < 16)
		_conn_sub[subtype]++;
	if (subtype == 5) {
		_conn_probe_rsp++;
		if (memcmp(pkt + 4, bsp_wifi_dev()->mac, 6) == 0)
			_conn_prsp_to_us++;
	}
	if (subtype == 11) {                         /* auth response */
		uint16_t seq = (uint16_t)(pkt[26] | (pkt[27] << 8));
		uint16_t st = (uint16_t)(pkt[28] | (pkt[29] << 8));
		if (seq == 2)
			_auth_done = (st == 0) ? 1 : -1;
	} else if (subtype == 1) {                   /* assoc response */
		_assoc_status = (int)(pkt[26] | (pkt[27] << 8));
		_conn_aid = (uint16_t)((pkt[28] | (pkt[29] << 8)) & 0x3fff);
		_assoc_done = 1;
	}
}

static uint32_t _build_auth(uint8_t* f, const uint8_t* bssid,
		const uint8_t* mac) {
	memset(f, 0, 30);
	f[0] = 0xb0;                                 /* mgmt / auth */
	memcpy(f + 4, bssid, 6);
	memcpy(f + 10, mac, 6);
	memcpy(f + 16, bssid, 6);
	f[26] = 1;                                   /* auth seq 1, open system */
	return 30;
}

/* WPA2-PSK / CCMP only: version 1, group CCMP, pairwise CCMP, AKM PSK.
 * The same bytes go into the association request and the EAPOL-Key M2:
 * the AP deauthenticates if the Msg2 RSN IE differs from the assoc one. */
static const uint8_t _assoc_rsn_ie[22] = {
	48, 20,
	0x01, 0x00,
	0x00, 0x0f, 0xac, 0x04,
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x02,
	0x00, 0x00,
};

static uint32_t _build_assoc(uint8_t* f, const uint8_t* bssid,
		const uint8_t* mac, const char* ssid, int rsn) {
	static const uint8_t rates[] = {0x82, 0x84, 0x8b, 0x96,
			0x0c, 0x12, 0x18, 0x24};
	static const uint8_t xrates[] = {0x30, 0x48, 0x60, 0x6c};
	uint32_t n = 24;
	uint8_t sl = (uint8_t)strlen(ssid);
	uint16_t cap = (uint16_t)(0x0421 | (rsn ? 0x0010 : 0)); /* ESS|SP|SS +P */

	memset(f, 0, 160);
	f[0] = 0x00;                                 /* mgmt / assoc request */
	memcpy(f + 4, bssid, 6);
	memcpy(f + 10, mac, 6);
	memcpy(f + 16, bssid, 6);
	f[n++] = (uint8_t)(cap & 0xff);
	f[n++] = (uint8_t)(cap >> 8);
	f[n++] = 10; f[n++] = 0;                     /* listen interval */
	f[n++] = 0; f[n++] = sl;
	memcpy(f + n, ssid, sl); n += sl;
	f[n++] = 1; f[n++] = sizeof(rates);
	memcpy(f + n, rates, sizeof(rates)); n += sizeof(rates);
	f[n++] = 50; f[n++] = sizeof(xrates);
	memcpy(f + n, xrates, sizeof(xrates)); n += sizeof(xrates);
	if (rsn) {
		memcpy(f + n, _assoc_rsn_ie, sizeof(_assoc_rsn_ie));
		n += sizeof(_assoc_rsn_ie);
	}
	return n;
}

static void _conn_fail(const char* why) {
	snprintf(_conn_msg, sizeof(_conn_msg), "%s", why);
	_conn_state = CONN_FAILED;
	klog("orin wland: connect failed: %s\n", why);
}

/* ---------------- data path thread ---------------- */

static void _data_rx(void* ctx, const uint8_t* pkt, uint32_t len, int is_c2h,
		int8_t rssi) {
	uint16_t fc;
	uint8_t eth[1600];
	int elen;

	(void)ctx; (void)rssi;
	if (is_c2h || len < 24)
		return;
	fc = (uint16_t)(pkt[0] | (pkt[1] << 8));
	if ((fc & 0x000c) == 0) {                /* management */
		uint8_t sub = (uint8_t)((fc >> 4) & 0xf);
		if ((sub == 10 || sub == 12) && len >= 26 &&
				memcmp(pkt + 10, _conn_bssid, 6) == 0) {
			_connected = 0;
			_data_run = 0;
			klog("orin wland: %s from AP reason=%u\n",
					sub == 12 ? "disassoc" : "deauth",
					(unsigned)(pkt[24] | (pkt[25] << 8)));
		}
		return;
	}
	elen = _eth_from_80211(pkt, len, eth);
	if (elen <= 0)
		return;
	if (_rxq != NULL && queue_buffer_push(_rxq, eth, elen) > 0)
		_rx_pushed = 1;
}

static void _drain_tx(void) {
	uint8_t eth[1600];

	while (_txq != NULL && bsp_wifi_tx_data_writable()) {
		int len = queue_buffer_pop(_txq, eth, sizeof(eth));
		if (len <= 0)
			break;
		if (_tx_frame_tods(_conn_bssid, eth, (uint32_t)len,
					_conn_rsn ? 1 : 0) != 0)
			break;
	}
}

static void* _data_thread(void* arg) {
	(void)arg;
	while (_data_run) {
		uint32_t got = bsp_wifi_rx_poll(_data_rx, NULL, 64);
		_drain_tx();
		if (_rx_pushed && _wdev != NULL) {
			_rx_pushed = 0;
			vfs_wakeup(_wdev->mnt_info.node, VFS_EVT_RD);
		}
		usleep(got != 0 ? 300 : 2000);
	}
	return NULL;
}

static void _data_start(void) {
	pthread_t tid;
	if (_data_run)
		return;
	_data_run = 1;
	if (pthread_create(&tid, NULL, _data_thread, NULL) == 0)
		pthread_detach(tid);
	else
		_data_run = 0;
}

static void _data_stop(void) {
	_data_run = 0;
	_connected = 0;
	usleep(15000);
}

/* ---------------- netd device contract ---------------- */

static int net_read(vdevice_t* dev, int fd, int from_pid, fsinfo_t* node,
		void* buf, int size, off_t offset, void* p) {
	(void)dev; (void)fd; (void)from_pid; (void)node; (void)p;
	if (_rxq == NULL)
		return VFS_ERR_RETRY;
	if (offset == NETDEV_RX_BATCH_OFFSET) {
		uint8_t* out = (uint8_t*)buf;
		int total = 0, frames = 0;
		while (frames < (int)NETDEV_RX_BATCH_FRAMES && total + 2 <= size) {
			uint8_t frame[1600];
			int len = queue_buffer_pop(_rxq, frame, sizeof(frame));
			if (len <= 0)
				break;
			if (total + 2 + len > size)
				break;
			out[total] = (uint8_t)len;
			out[total + 1] = (uint8_t)(len >> 8);
			memcpy(out + total + 2, frame, (size_t)len);
			total += 2 + len;
			frames++;
		}
		return total > 0 ? total : VFS_ERR_RETRY;
	}
	{
		int len = queue_buffer_pop(_rxq, (uint8_t*)buf, size);
		return len > 0 ? len : VFS_ERR_RETRY;
	}
}

static int net_write(vdevice_t* dev, int fd, int from_pid, fsinfo_t* node,
		const void* buf, int size, off_t offset, void* p) {
	const uint8_t* in = (const uint8_t*)buf;
	int off = 0;

	(void)dev; (void)fd; (void)from_pid; (void)node; (void)offset; (void)p;
	if (!_connected || _txq == NULL)
		return VFS_ERR_RETRY;
	while (off + 2 <= size) {
		int flen = in[off] | (in[off + 1] << 8);
		if (flen <= 0 || flen > 1514 || off + 2 + flen > size)
			break;
		if (queue_buffer_push(_txq, (uint8_t*)(in + off + 2),
					flen) != flen)
			break;
		off += 2 + flen;
	}
	return off > 0 ? off : VFS_ERR_RETRY;
}

static uint32_t net_check_poll_events(vdevice_t* dev, int fd, int from_pid,
		fsinfo_t* node, void* p) {
	uint32_t ev = 0;
	(void)dev; (void)fd; (void)from_pid; (void)node; (void)p;
	if (_rxq != NULL && queue_buffer_check(_rxq) > 0)
		ev |= VFS_EVT_RD;
	if (_connected && _txq != NULL && queue_buffer_check(_txq) < 240)
		ev |= VFS_EVT_WR;
	return ev;
}

static int wl_mounted(vdevice_t* dev, ewokos_addr_t node, void* p) {
	(void)node; (void)p;
	_wdev = dev;
	return 0;
}

static void _conn_run(void) {
	const uint8_t* mac = bsp_wifi_dev()->mac;
	uint8_t f[192], bssid[6], ch = 0;
	int rsn = 0, idx = -1, i, attempt;
	uint32_t n;

	pthread_mutex_lock(&_ap_lock);
	for (i = 0; i < _nap; i++) {
		if (strcmp(_aps[i].ssid, _conn_ssid) == 0) {
			memcpy(bssid, _aps[i].bssid, 6);
			ch = _aps[i].channel;
			rsn = _aps[i].rsn;
			if (_aps[i].rsn_len != 0 &&
					_aps[i].rsn_len <= (int)sizeof(_conn_rsn_ie)) {
				memcpy(_conn_rsn_ie, _aps[i].rsn_ie, _aps[i].rsn_len);
				_conn_rsn_len = _aps[i].rsn_len;
			} else {
				_conn_rsn_len = 0;
			}
			idx = i;
			break;
		}
	}
	pthread_mutex_unlock(&_ap_lock);
	if (idx < 0) {
		_conn_fail("ssid not in scan list");
		return;
	}
	memcpy(_conn_bssid, bssid, 6);
	_conn_ch = ch;
	klog("orin wland: connecting ssid=%s bssid=%02x:%02x:%02x:%02x:%02x:%02x "
			"ch=%u rsn=%d\n", _conn_ssid, bssid[0], bssid[1], bssid[2],
			bssid[3], bssid[4], bssid[5], ch, rsn);
	bsp_wifi_set_bssid(bssid);               /* port 0 target BSSID */
	if (bsp_wifi_set_channel(ch, 0) != 0) {
		_conn_fail("channel set failed");
		return;
	}
	usleep(5000);

	/* unicast probe to the AP first: its (unicast) probe response proves
	 * both unicast TX and RX-of-unicast-to-us work before auth is sent.
	 * Promiscuous RCR is enabled for the whole connect so a reply dropped
	 * by the address match is still seen here. */
	bsp_wifi_set_promisc(1);
	_conn_mgmt_seen = 0;
	_conn_last_sub = -1;
	_conn_probe_rsp = 0;
	_conn_prsp_to_us = 0;
	_conn_tx_fail = 0;
	_conn_auth_tx = 0;
	memset((void*)_conn_sub, 0, sizeof(_conn_sub));
	{
		uint8_t pf[64];
		uint32_t pn = 24;
		static const uint8_t rates[] = {0x82, 0x84, 0x8b, 0x96,
			0x0c, 0x12, 0x18, 0x24};
		memset(pf, 0, sizeof(pf));
		pf[0] = 0x40;
		memcpy(pf + 4, bssid, 6);
		memcpy(pf + 10, mac, 6);
		memcpy(pf + 16, bssid, 6);
		pf[pn++] = 0; pf[pn++] = 0;
		pf[pn++] = 1; pf[pn++] = sizeof(rates);
		memcpy(pf + pn, rates, sizeof(rates)); pn += sizeof(rates);
		pf[pn++] = 3; pf[pn++] = 1; pf[pn++] = ch;
		/* control: broadcast probe (scan-style), then directed probe */
		memset(pf + 4, 0xff, 6);
		memset(pf + 16, 0xff, 6);
		bsp_wifi_tx_mgmt(pf, pn);
		for (i = 0; i < 30 && !_conn_prsp_to_us; i++) {
			bsp_wifi_rx_poll(_conn_rx, NULL, 32);
			usleep(5000);
		}
		memcpy(pf + 4, bssid, 6);
		memcpy(pf + 16, bssid, 6);
		bsp_wifi_tx_mgmt(pf, pn);
		for (i = 0; i < 30 && !_conn_prsp_to_us; i++) {
			bsp_wifi_rx_poll(_conn_rx, NULL, 32);
			usleep(5000);
		}
	}

	_conn_state = CONN_AUTH;
	_auth_done = 0;
	for (attempt = 0; attempt < 3 && _auth_done == 0; attempt++) {
		n = _build_auth(f, bssid, mac);
		_conn_auth_tx++;
		if (bsp_wifi_tx_mgmt(f, n) != 0)
			_conn_tx_fail++;
		for (i = 0; i < 60 && _auth_done == 0; i++) {
			bsp_wifi_rx_poll(_conn_rx, NULL, 32);
			usleep(5000);
		}
	}
	if (_auth_done != 1) {
		char why[200];
		snprintf(why, sizeof(why),
				"%s ch=%u bcn=%d prsp=%d auth=%d deauth=%d "
				"assoc_r=%d tx=%d tx_fail=%d",
				_auth_done < 0 ? "auth rejected" : "auth timeout",
				ch, _conn_sub[8], _conn_sub[5], _conn_sub[11],
				_conn_sub[12], _conn_sub[1], _conn_auth_tx,
				_conn_tx_fail);
		{ size_t n = strlen(why);
		  snprintf(why + n, sizeof(why) - n, " prsp_us=%d",
				_conn_prsp_to_us); }
		bsp_wifi_set_promisc(0);
		_conn_fail(why);
		return;
	}

	_conn_state = CONN_ASSOC;
	_assoc_done = 0;
	for (attempt = 0; attempt < 3 && !_assoc_done; attempt++) {
		n = _build_assoc(f, bssid, mac, _conn_ssid, rsn);
		bsp_wifi_tx_mgmt(f, n);
		for (i = 0; i < 100 && !_assoc_done; i++) {
			bsp_wifi_rx_poll(_conn_rx, NULL, 32);
			usleep(5000);
		}
	}
	if (!_assoc_done) {
		char why[200];
		snprintf(why, sizeof(why), "assoc timeout (mgmt_seen=%d)",
				_conn_mgmt_seen);
		bsp_wifi_set_promisc(0);
		_conn_fail(why);
		return;
	}
	if (_assoc_status != 0) {
		snprintf(_conn_msg, sizeof(_conn_msg), "assoc status %d",
				_assoc_status);
		_conn_state = CONN_FAILED;
		slog("orin wland: connect failed: %s\n", _conn_msg);
		return;
	}
	bsp_wifi_set_promisc(0);
	bsp_wifi_link(bssid, _conn_aid, 2);
	_conn_rsn = rsn;
	snprintf(_conn_msg, sizeof(_conn_msg), "associated");
	_conn_state = CONN_LINKED;
	klog("orin wland: associated ch %u aid %u bssid=%02x:%02x:%02x:%02x:%02x:%02x rsn=%d\n",
			ch, _conn_aid, bssid[0], bssid[1], bssid[2], bssid[3],
			bssid[4], bssid[5], rsn);

	if (rsn) {
		uint32_t t0;
		if (_conn_pass[0] == 0) {
			_conn_fail("password required for WPA2");
			return;
		}
		{
			char hx[80]; int hn = 0;
			for (i = 0; i < _conn_rsn_len && i < 24 && hn < 70; i++)
				hn += snprintf(hx + hn, (size_t)(80 - hn), "%02x",
						_conn_rsn_ie[i]);
			klog("orin wland: ap rsn len=%d %s\n", _conn_rsn_len, hx);
		}
		if (wpa_init(_conn_ssid, _conn_pass, mac, bssid, _assoc_rsn_ie,
					(int)sizeof(_assoc_rsn_ie)) != 0) {
			_conn_fail("wpa init failed");
			return;
		}
		snprintf(_conn_msg, sizeof(_conn_msg), "handshake");
		t0 = (uint32_t)kernel_tic_ms(0);
		while (!wpa_ready() && !wpa_failed() &&
				(int32_t)((uint32_t)kernel_tic_ms(0) - t0) < 25000) {
			bsp_wifi_rx_poll(_conn_rx, NULL, 32);
			wpa_poll();
			usleep(5000);
		}
		if (!wpa_ready()) {
			char why[200];
			snprintf(why, sizeof(why), "wpa %s: %s (%s)",
					wpa_failed() ? "failed" : "timeout",
					wpa_error(), wpa_state_name());
			_conn_fail(why);
			return;
		}
	}
	_connected = 1;
	_link_gen++;
	snprintf(_conn_msg, sizeof(_conn_msg), "%s ch %u aid %u",
			rsn ? "connected WPA2-PSK CCMP" : "connected open",
			ch, _conn_aid);
	klog("orin wland: %s wpa=%s\n", _conn_msg, wpa_state_name());
	_data_start();
}

static void* _conn_thread(void* arg) {
	(void)arg;
	_conn_run();
	return NULL;
}

/* ---------------- commands ---------------- */


static const char* _state_name(void) {
	if (_init_error)
		return "error";
	if (!_brought_up)
		return "idle";
	if (_connected)
		return "connected";
	if (_scanning)
		return "scanning";
	if (_conn_state == CONN_AUTH || _conn_state == CONN_ASSOC)
		return "connecting";
	if (_conn_state == CONN_LINKED)
		return "associated";
	return "ready";
}

static char* cmd_state(void) {
	bsp_wifi_t* d = bsp_wifi_dev();
	json_var_t* obj = json_var_new_obj(NULL, NULL);
	char mac[18] = "";
	char* out;

	if (obj == NULL)
		return NULL;
	if (_brought_up)
		fmt_mac(d->mac, mac, sizeof(mac));
	json_var_add(obj, "state", json_var_new_str(_state_name()));
	json_var_add(obj, "ok", json_var_new_bool(_brought_up));
	json_var_add(obj, "error", json_var_new_int(_init_error));
	json_var_add(obj, "chip", json_var_new_str("RTL8822CE"));
	json_var_add(obj, "mac", json_var_new_str(mac));
	json_var_add(obj, "mac_ready", json_var_new_bool(mac[0] != 0));
	json_var_add(obj, "fw_ready", json_var_new_bool(d->fw_loaded != 0));
	json_var_add(obj, "fw_version", json_var_new_int(
				(d->fw_ver << 8) | d->fw_subver));
	json_var_add(obj, "channel", json_var_new_int(d->channel));
	json_var_add(obj, "scan_ready", json_var_new_bool(_scan_ready));
	json_var_add(obj, "aps", json_var_new_int(_nap));
	json_var_add(obj, "connected", json_var_new_bool(_connected != 0));
	json_var_add(obj, "conn_msg", json_var_new_str(_conn_msg));
	json_var_add(obj, "aid", json_var_new_int(_conn_aid));
	{
		char wst[96];
		wpa_status(wst, sizeof(wst));
		json_var_add(obj, "wpa", json_var_new_str(wst));
		json_var_add(obj, "rx_q", json_var_new_int(
					_rxq ? queue_buffer_check(_rxq) : 0));
		json_var_add(obj, "tx_q", json_var_new_int(
					_txq ? queue_buffer_check(_txq) : 0));
	}
	{
		uint32_t c2h = 0, data = 0, err = 0, tagerr = 0, pend = 0;
		uint32_t pg = 0;
		if (_brought_up) {
			bsp_wifi_rx_stats(&c2h, &data, &err, &tagerr, &pend);
			pg = (uint32_t)bsp_wifi_rw(0x023e);
		}
		json_var_add(obj, "rx_data", json_var_new_int((int)data));
		json_var_add(obj, "rx_c2h", json_var_new_int((int)c2h));
		json_var_add(obj, "rx_err", json_var_new_int((int)err));
		json_var_add(obj, "rx_pend", json_var_new_int((int)pend));
		json_var_add(obj, "mg_pg", json_var_new_int((int)pg));
	}
	json_var_add(obj, "reason", json_var_new_str(!_brought_up ?
				"bring-up incomplete" :
				(_scan_ready ? "2.4/5GHz active scan available"
				             : "no scan yet")));
	out = json_var_to_cstr(obj);
	json_var_unref(obj);
	return out;
}

static char* cmd_list(void) {
	json_var_t* arr = json_var_new_array();
	char* out;
	int i;

	if (arr == NULL)
		return NULL;
	pthread_mutex_lock(&_ap_lock);
	for (i = 0; i < _nap; i++) {
		ap_t* ap = &_aps[i];
		json_var_t* item = json_var_new_obj(NULL, NULL);
		char bssid[18];

		fmt_mac(ap->bssid, bssid, sizeof(bssid));
		json_var_add(item, "id", json_var_new_int(i));
		json_var_add(item, "ssid", json_var_new_str(ap->ssid));
		json_var_add(item, "bssid", json_var_new_str(bssid));
		json_var_add(item, "rssi", json_var_new_int(ap->rssi));
		json_var_add(item, "channel", json_var_new_int(ap->channel));
		json_var_add(item, "selected", json_var_new_bool(false));
		json_var_add(item, "type", json_var_new_str("ESS"));
		json_var_add(item, "auth", json_var_new_str(
					ap->rsn ? "WPA2" : "open"));
		json_var_add(item, "cipher", json_var_new_str(ap->rsn ? "CCMP" : ""));
		json_var_array_add(arr, item);
	}
	pthread_mutex_unlock(&_ap_lock);
	out = json_var_to_cstr(arr);
	json_var_unref(arr);
	return out;
}

static char* cmd_info(void) {
	char* buf = malloc(1024);
	if (buf != NULL)
		bsp_wifi_report(buf, 1024);
	return buf;
}

static char* cmd_reg(int argc, char** argv) {
	char* buf = malloc(96);
	if (buf == NULL)
		return NULL;
	if (!_brought_up || argc < 2) {
		snprintf(buf, 96, _brought_up ? "usage: reg <hex>\n"
				: "not ready (error %d)\n", _init_error);
		return buf;
	}
	uint32_t off = (uint32_t)strtoul(argv[1], NULL, 16);
	snprintf(buf, 96, "%04x: %08x\n", off, bsp_wifi_rl(off));
	return buf;
}

/* debug: wreg <hex off> <hex val>  (32-bit MMIO write, prints old/new) */
static char* cmd_wreg(int argc, char** argv) {
	char* buf = malloc(128);
	if (buf == NULL)
		return NULL;
	if (!_brought_up || argc < 3) {
		snprintf(buf, 128, _brought_up ? "usage: wreg <off> <val>\n"
				: "not ready (error %d)\n", _init_error);
		return buf;
	}
	uint32_t off = (uint32_t)strtoul(argv[1], NULL, 16);
	uint32_t val = (uint32_t)strtoul(argv[2], NULL, 16);
	uint32_t old = bsp_wifi_rl(off);
	bsp_wifi_wl(off, val);
	snprintf(buf, 128, "%04x: %08x -> %08x\n", off, old, bsp_wifi_rl(off));
	return buf;
}

/* debug: wrf <path> <hex addr> <hex val> (full-mask RF write) */
static char* cmd_wrf(int argc, char** argv) {
	char* buf = malloc(128);
	if (buf == NULL)
		return NULL;
	if (!_brought_up || argc < 4) {
		snprintf(buf, 128, _brought_up ? "usage: wrf <path> <addr> <val>\n"
				: "not ready (error %d)\n", _init_error);
		return buf;
	}
	uint32_t path = (uint32_t)strtoul(argv[1], NULL, 16) & 1u;
	uint32_t addr = (uint32_t)strtoul(argv[2], NULL, 16) & 0xffu;
	uint32_t val = (uint32_t)strtoul(argv[3], NULL, 16);
	uint32_t old = bsp_wifi_read_rf((uint8_t)path, addr, 0xfffffu);
	bsp_wifi_write_rf((uint8_t)path, addr, 0xfffffu, val);
	snprintf(buf, 128, "rf%u[%02x]: %06x -> %06x\n", path, addr, old,
			bsp_wifi_read_rf((uint8_t)path, addr, 0xfffffu));
	return buf;
}

static char* cmd_rf(int argc, char** argv) {
	char* buf = malloc(96);
	if (buf == NULL)
		return NULL;
	if (!_brought_up || argc < 3) {
		snprintf(buf, 96, "usage: rf <path> <addr>\n");
		return buf;
	}
	uint32_t path = (uint32_t)strtoul(argv[1], NULL, 16) & 1u;
	uint32_t addr = (uint32_t)strtoul(argv[2], NULL, 16) & 0xffu;
	snprintf(buf, 96, "rf%u[%02x]: %06x\n", path, addr,
			bsp_wifi_read_rf((uint8_t)path, addr, 0xfffffu));
	return buf;
}

static char* cmd_efuse(void) {
	bsp_wifi_t* d = bsp_wifi_dev();
	char* buf;
	int n = 0;

	if (!_brought_up)
		return NULL;
	buf = malloc(BSP_WIFI_EFUSE_PHYS * 3 + 8);
	if (buf == NULL)
		return NULL;
	for (uint32_t i = 0; i < BSP_WIFI_EFUSE_PHYS; i++)
		n += snprintf(buf + n, (size_t)(BSP_WIFI_EFUSE_PHYS * 3 + 8 - n),
				"%02x ", d->efuse_phys[i]);
	buf[n] = '\0';
	return buf;
}

static char* wl_cmd(vdevice_t* dev, int from_pid, int argc, char** argv, void* p) {
	(void)dev; (void)from_pid; (void)p;
	if (argc < 1 || argv == NULL || argv[0] == NULL)
		return NULL;
	if (strcmp(argv[0], "state") == 0)
		return cmd_state();
	if (strcmp(argv[0], "list") == 0)
		return cmd_list();
	if (strcmp(argv[0], "info") == 0)
		return cmd_info();
	if (strcmp(argv[0], "reg") == 0)
		return cmd_reg(argc, argv);
	if (strcmp(argv[0], "wreg") == 0)
		return cmd_wreg(argc, argv);
	if (strcmp(argv[0], "rf") == 0)
		return cmd_rf(argc, argv);
	if (strcmp(argv[0], "wrf") == 0)
		return cmd_wrf(argc, argv);
	if (strcmp(argv[0], "efuse") == 0)
		return cmd_efuse();
	if (strcmp(argv[0], "scan") == 0) {
		char* buf = malloc(64);
		if (_scanning) {
			if (buf)
				snprintf(buf, 64, "busy: scan running");
			return buf;
		}
		if (_connected)
			_data_stop();
		_scan_start();
		if (buf)
			snprintf(buf, 64, "%s", _scanning ? "scan started"
					: "scan unavailable");
		return buf;
	}
	if (strcmp(argv[0], "connect") == 0) {
		char* buf = malloc(96);
		if (argc < 2) {
			if (buf)
				snprintf(buf, 96, "usage: connect <ssid> [pass]");
			return buf;
		}
		if (!_brought_up || _scanning ||
				_conn_state == CONN_AUTH || _conn_state == CONN_ASSOC) {
			if (buf)
				snprintf(buf, 96, "busy");
			return buf;
		}
		if (_connected)
			_data_stop();
		snprintf(_conn_ssid, sizeof(_conn_ssid), "%s", argv[1]);
		snprintf(_conn_pass, sizeof(_conn_pass), "%s",
				argc >= 3 ? argv[2] : "");
		_conn_state = CONN_AUTH;
		snprintf(_conn_msg, sizeof(_conn_msg), "authenticating");
		pthread_t tid;
		if (pthread_create(&tid, NULL, _conn_thread, NULL) == 0)
			pthread_detach(tid);
		if (buf)
			snprintf(buf, 96, "connect started: %s", argv[1]);
		return buf;
	}
	if (strcmp(argv[0], "help") == 0) {
		char* buf = malloc(256);
		if (buf != NULL)
			snprintf(buf, 256,
					"state | scan | list | connect <ssid> [pass] | info | reg/wreg | rf/wrf | efuse | help\n"
					"stage: scan + auth/assoc + WPA2-PSK/CCMP + netd data path\n");
		return buf;
	}
	return NULL;
}

static int wl_dcntl(vdevice_t* dev, int from_pid, int cmd, proto_t* in,
		proto_t* ret, void* p) {
	bsp_wifi_t* d = bsp_wifi_dev();
	(void)dev; (void)from_pid; (void)in; (void)p;

	/* netd (ether_tap) contract */
	if (cmd == 0) {
		if (ret == NULL || !_brought_up)
			return VFS_ERR_RETRY;
		PF->add(ret, d->mac, sizeof(d->mac));
		return 0;
	}
	if (cmd == 1) {
		if (ret == NULL)
			return -1;
		PF->addi(ret, _rxq ? queue_buffer_check(_rxq) : 0);
		return 0;
	}
	if (cmd == 2) {
		if (ret == NULL)
			return -1;
		PF->addi(ret, _connected ? 3 : 0);
		return 0;
	}
	if (cmd == NETDEV_LINK_QUERY) {
		if (ret == NULL)
			return -1;
		PF->addi(ret, (int)_link_gen);
		return 0;
	}
	if (cmd == NETDEV_RX_BATCH_QUERY) {
		if (ret == NULL)
			return -1;
		PF->addi(ret, NETDEV_RX_BATCH_V1);
		return 0;
	}

	if (cmd == ORIN_WL_CMD_GET_INFO) {
		if (ret == NULL)
			return -1;
		PF->add(ret, d, sizeof(*d));
		return 0;
	}
	if (cmd == ORIN_WL_CMD_GET_MAC) {
		if (ret == NULL)
			return -1;
		if (!_brought_up)
			return -1;
		PF->add(ret, d->mac, sizeof(d->mac));
		return 0;
	}
	if (cmd == ORIN_WL_CMD_READ_REG) {
		if (in == NULL || ret == NULL)
			return -1;
		int off = proto_read_int(in);
		if (off < 0 || !_brought_up)
			return -1;
		PF->addi(ret, (int)bsp_wifi_rl((uint32_t)off));
		return 0;
	}
	return -1;
}

int main(int argc, char** argv) {
	const char* node = argc > 1 ? argv[1] : WL_NODE;

	if (dev_get_pid(node) >= 0) {
		slog("orin wland: %s already owned\n", node);
		return 0;
	}
	_setup();
	_rxq = queue_buffer_alloc(256, 1600);
	_txq = queue_buffer_alloc(256, 1600);
	if (_rxq == NULL || _txq == NULL)
		klog("orin wland: frame queues allocation failed\n");

	vdevice_t dev;
	memset(&dev, 0, sizeof(dev));
	strcpy(dev.desc, "RTL8822CE wlan");
	dev.mounted = wl_mounted;
	dev.read = net_read;
	dev.write = net_write;
	dev.check_poll_events = net_check_poll_events;
	dev.cmd = wl_cmd;
	dev.dev_cntl = wl_dcntl;
	slog("orin wland: serving %s (state=%s)\n", node, _state_name());
	return device_run(&dev, node, FS_TYPE_CHAR, 0666, false);
}
