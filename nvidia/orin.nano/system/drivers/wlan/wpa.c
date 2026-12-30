/*
 * wpa.c - WPA2-PSK/CCMP supplicant for the RTL8822CE wland.
 *
 * EAPOL-Key 4-way handshake, descriptor version 2:
 *   M1 (ANonce)  -> M2 (SNonce, RSN IE, MIC)
 *   M3 (ANonce, wrapped GTK, MIC) -> install PTK/GTK -> M4 (MIC)
 * Crypto: hmac-sha1 (PTK PRF + MIC), PBKDF2-SHA1 (PMK), RFC 3394 unwrap.
 */
#include "wpa.h"
#include "aes.h"
#include "pbkdf2.h"

#include <bsp/bsp_wifi.h>
#include <ewoksys/kernel_tic.h>
#include <stdio.h>
#include <string.h>

extern int wland_tx_eapol(const uint8_t* eapol, int len);

enum { WPA_OFF, WPA_WAIT1, WPA_SEND2, WPA_WAIT3, WPA_PAIR, WPA_GROUP,
	WPA_SEND4, WPA_CONNECTED, WPA_ERROR };
static const char* const _names[] = {
	"off", "message1", "send2", "message3", "pairwise-key", "group-key",
	"send4", "connected", "error"
};

/* Fallback RSN IE: WPA2-PSK / CCMP only */
static const uint8_t _rsn_default[22] = {
	48, 20,
	0x01, 0x00,
	0x00, 0x0f, 0xac, 0x04,
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
	0x01, 0x00, 0x00, 0x0f, 0xac, 0x02,
	0x00, 0x00,
};

static struct {
	int state;
	unsigned messages, bad, mic_err;
	uint8_t pmk[32], ptk[48];
	uint8_t anonce[32], snonce[32];
	uint8_t replay1[8], replay3[8];
	uint8_t mac[6], bssid[6];
	uint8_t gtk[16], rsc[8];
	unsigned gtk_index;
	uint8_t rsn[128];
	int rsn_len;
	uint8_t m2[512], m4[99];
	uint32_t deadline_ms;
	const char* err;
} w;

static uint16_t _be16(const uint8_t* p) {
	return (uint16_t)((p[0] << 8) | p[1]);
}

static void _putbe16(uint8_t* p, unsigned v) {
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static int _eqmem(const uint8_t* a, const uint8_t* b, unsigned n) {
	unsigned d = 0;
	while (n--)
		d |= *a++ ^ *b++;
	return d == 0;
}

static void _fail(const char* why) {
	w.err = why;
	w.state = WPA_ERROR;
	memset(w.pmk, 0, sizeof(w.pmk));
	memset(w.ptk, 0, sizeof(w.ptk));
	klog("orin wpa: failed: %s\n", why);
}

static int _hmac(const uint8_t* key, int klen, const uint8_t* p, int plen,
		uint8_t out[20]) {
	sha1_hmac(key, klen, p, plen, out);
	return 0;
}

static uint32_t _ticks(void) {
	return (uint32_t)kernel_tic_ms(0);
}

/* nonce: mix the platform tick, addresses and the AP nonce */
static void _make_snonce(void) {
	uint8_t in[32 + 12 + 4];
	uint8_t h[20];
	memcpy(in, w.anonce, 32);
	memcpy(in + 32, w.mac, 6);
	memcpy(in + 38, w.bssid, 6);
	in[44] = (uint8_t)_ticks();
	in[45] = (uint8_t)(_ticks() >> 8);
	in[46] = (uint8_t)(_ticks() >> 16);
	in[47] = (uint8_t)(_ticks() >> 24);
	_hmac((const uint8_t*)"orin-snonce-seed", 16, in, sizeof(in), h);
	memcpy(w.snonce, h, 20);
	in[0] ^= 0x5a;
	_hmac((const uint8_t*)"orin-snonce-seed", 16, in, sizeof(in), h);
	memcpy(w.snonce + 20, h, 12);
}

/* PTK = PRF-384(PMK, "Pairwise key expansion", min(AA,SPA)..max..min(AN,SN)..max) */
static int _derive_ptk(void) {
	static const char label[] = "Pairwise key expansion";
	uint8_t msg[100], hash[20];
	unsigned pos = sizeof(label) - 1;      /* 22, no NUL */
	const uint8_t *lo, *hi;

	memcpy(msg, label, pos);
	msg[pos++] = 0x00;                     /* PRF separator: A || 0x00 || B */
	lo = memcmp(w.mac, w.bssid, 6) < 0 ? w.mac : w.bssid;
	hi = lo == w.mac ? w.bssid : w.mac;
	memcpy(msg + pos, lo, 6); pos += 6;
	memcpy(msg + pos, hi, 6); pos += 6;
	lo = memcmp(w.snonce, w.anonce, 32) < 0 ? w.snonce : w.anonce;
	hi = lo == w.snonce ? w.anonce : w.snonce;
	memcpy(msg + pos, lo, 32); pos += 32;
	memcpy(msg + pos, hi, 32); pos += 32;
	for (unsigned i = 0; i < 3; i++) {
		msg[pos] = (uint8_t)i;
		_hmac(w.pmk, 32, msg, (int)pos + 1, hash);
		unsigned n = (i == 2) ? 8 : 20;
		memcpy(w.ptk + i * 20, hash, n);
	}
	memset(hash, 0, sizeof(hash));
	return 0;
}

static void _fill_response(uint8_t* p, unsigned info, const uint8_t replay[8],
		unsigned len) {
	memset(p, 0, len);
	p[0] = 2;                       /* EAPOL version 2004 */
	p[1] = 3;                       /* EAPOL-Key */
	_putbe16(p + 2, len - 4);
	p[4] = 2;                       /* RSN key descriptor */
	_putbe16(p + 5, info);
	_putbe16(p + 7, 0);             /* M2/M4 carry key length 0 (wpa_supplicant) */
	memcpy(p + 9, replay, 8);
}

static void _add_mic(uint8_t* p, unsigned len) {
	uint8_t hash[20];
	memset(p + 81, 0, 16);
	_hmac(w.ptk, 16, p, (int)len, hash);
	memcpy(p + 81, hash, 16);
}

static int _check_mic(const uint8_t* p, unsigned len) {
	uint8_t copy[1024], hash[20];
	if (len > sizeof(copy))
		return -1;
	memcpy(copy, p, len);
	memset(copy + 81, 0, 16);
	_hmac(w.ptk, 16, copy, (int)len, hash);
	int ok = _eqmem(hash, p + 81, 16) ? 0 : -1;
	memset(hash, 0, sizeof(hash));
	return ok;
}

/* Parse the unwrapped key data of M3: RSN IE + GTK KDE (+ 802.11 padding) */
static int _parse_key_data(const uint8_t* buf, int len) {
	int pos = 0;
	int found = 0;

	while (pos < len) {
		if (buf[pos] == 0xdd && (pos + 1 == len || buf[pos + 1] == 0)) {
			for (int i = pos + 1; i < len; i++)
				if (buf[i] != 0)
					return -1;
			break;
		}
		if (len - pos < 2 || buf[pos + 1] > len - pos - 2)
			return -1;
		int n = buf[pos + 1];
		const uint8_t* v = buf + pos;
		if (v[0] == 48) {
			/* AP RSN IE: accepted (we enforce CCMP/PSK by our own assoc) */
		} else if (v[0] == 221 && n >= 4 &&
				memcmp(v + 2, "\x00\x0f\xac\x01", 4) == 0) {
			if (found || n != 22 || (v[6] & 0xf8) || v[7])
				return -1;
			w.gtk_index = v[6] & 3;
			memcpy(w.gtk, v + 8, 16);
			found = 1;
		}
		pos += n + 2;
	}
	return found ? 0 : -1;
}

static int _unwrap_key_data(const uint8_t* in, unsigned len, uint8_t* out) {
	if (len < 24 || len > 512 || (len & 7))
		return -1;
	if (aes_key_unwrap(w.ptk + 16, in, len, out) != 0)
		return -1;
	return (int)(len - 8);
}

int wpa_init(const char* ssid, const char* pass, const uint8_t mac[6],
		const uint8_t bssid[6], const uint8_t* rsn_ie, int rsn_len) {
	size_t n;
	uint8_t seed[41], h[20];

	memset(&w, 0, sizeof(w));
	if (ssid == NULL || pass == NULL || !*ssid || strlen(ssid) > 32)
		return -1;
	n = strlen(pass);
	if (n < 8 || n > 63)
		return -1;
	PKCS5_PBKDF2_HMAC((const unsigned char*)pass, n,
			(const unsigned char*)ssid, strlen(ssid), 4096, 32, w.pmk);
	memcpy(w.mac, mac, 6);
	memcpy(w.bssid, bssid, 6);
	if (rsn_ie != NULL && rsn_len >= 2 && rsn_len <= (int)sizeof(w.rsn)) {
		memcpy(w.rsn, rsn_ie, (size_t)rsn_len);
		w.rsn_len = rsn_len;
	} else {
		memcpy(w.rsn, _rsn_default, sizeof(_rsn_default));
		w.rsn_len = (int)sizeof(_rsn_default);
	}
	/* the seed for the SNonce keeps the per-link nonce distinct */
	memcpy(seed, w.bssid, 6);
	memcpy(seed + 6, w.mac, 6);
	memcpy(seed + 12, w.pmk, 32);
	_hmac(seed, 32, seed, 41, h);
	w.state = WPA_WAIT1;
	w.deadline_ms = _ticks() + 20000u;
	klog("orin wpa: init ssid=%s\n", ssid);
	return 0;
}

void wpa_receive(const uint8_t* p, int len) {
	unsigned info;

	if (w.state == WPA_OFF || w.state == WPA_ERROR)
		return;
	if (len < 99 || len > 1024 || (p[0] != 1 && p[0] != 2) || p[1] != 3 ||
			p[4] != 2 || _be16(p + 2) + 4 != (unsigned)len ||
			_be16(p + 97) + 99 != (unsigned)len) {
		w.bad++;
		if (w.bad <= 6)
			klog("orin wpa: bad hdr len=%d %02x %02x %02x %02x %02x %02x "
					"body=%u kd=%u\n", len, p[0], p[1], p[2], p[3],
					p[4], p[5], len < 4 ? 0 : _be16(p + 2),
					len < 99 ? 0 : _be16(p + 97));
		return;
	}
	info = _be16(p + 5);
	if ((info & 7) != 2 || (info & 0x0c00)) {
		w.bad++;
		if (w.bad <= 6)
			klog("orin wpa: bad info=%04x len=%d\n", info, len);
		return;
	}
	w.messages++;

	/* message 1: ANonce (key type pairwise, ack, not secure, no MIC) */
	if (info == 0x008a &&
			(w.state == WPA_WAIT1 || w.state == WPA_SEND2 ||
			 w.state == WPA_WAIT3)) {
		if (_be16(p + 7) != 16 || _be16(p + 97))
			return;
		if (w.state != WPA_WAIT1) {
			int cmp = memcmp(p + 9, w.replay1, 8);
			if (cmp < 0)
				return;
			if (cmp == 0) {
				if (_eqmem(p + 17, w.anonce, 32))
					w.state = WPA_SEND2;
				return;
			}
		}
		memcpy(w.anonce, p + 17, 32);
		memcpy(w.replay1, p + 9, 8);
		_make_snonce();
		_derive_ptk();
		_fill_response(w.m2, 0x010a, w.replay1, (unsigned)(99 + w.rsn_len));
		memcpy(w.m2 + 17, w.snonce, 32);
		_putbe16(w.m2 + 97, (unsigned)w.rsn_len);
		memcpy(w.m2 + 99, w.rsn, (size_t)w.rsn_len);
		_add_mic(w.m2, (unsigned)(99 + w.rsn_len));
		w.state = WPA_SEND2;
		klog("orin wpa: M1 received, M2 ready\n");
		return;
	}

	/* message 3: ANonce, wrapped GTK, MIC */
	if (info == 0x13ca && (w.state == WPA_WAIT3) && _be16(p + 7) == 16 &&
			_eqmem(p + 17, w.anonce, 32) &&
			memcmp(p + 9, w.replay1, 8) > 0) {
		uint8_t data[512];
		if (_check_mic(p, (unsigned)len) != 0) {
			w.mic_err++;
			_fail("message3-MIC");
			return;
		}
		int dlen = _unwrap_key_data(p + 99, _be16(p + 97), data);
		if (dlen < 0 || _parse_key_data(data, dlen) != 0) {
			_fail("message3-key-data");
			return;
		}
		memset(data, 0, sizeof(data));
		memcpy(w.replay3, p + 9, 8);
		memcpy(w.rsc, p + 65, 8);
		_fill_response(w.m4, 0x030a, w.replay3, sizeof(w.m4));
		_add_mic(w.m4, sizeof(w.m4));
		w.state = WPA_PAIR;
		klog("orin wpa: M3 verified, gtk index=%u\n", w.gtk_index);
		return;
	}
	w.bad++;
}

void wpa_poll(void) {
	if (w.state == WPA_OFF || w.state == WPA_ERROR || w.state == WPA_CONNECTED)
		return;
	if ((int32_t)(_ticks() - w.deadline_ms) >= 0) {
		_fail("handshake-timeout");
		return;
	}
	switch (w.state) {
	case WPA_SEND2:
		if (wland_tx_eapol(w.m2, 99 + w.rsn_len) >= 0)
			w.state = WPA_WAIT3;
		break;
	case WPA_PAIR:
		if (bsp_wifi_install_key(0, 0, w.ptk + 32, w.bssid) == 0)
			w.state = WPA_GROUP;
		break;
	case WPA_GROUP:
		if (bsp_wifi_install_key(1, (int)w.gtk_index, w.gtk,
					(const uint8_t*)"\xff\xff\xff\xff\xff\xff") == 0)
			w.state = WPA_SEND4;
		break;
	case WPA_SEND4:
		if (wland_tx_eapol(w.m4, sizeof(w.m4)) >= 0) {
			w.state = WPA_CONNECTED;
			memset(w.gtk, 0, sizeof(w.gtk));
			klog("orin wpa: 4-way handshake complete\n");
		}
		break;
	default:
		break;
	}
}

int wpa_ready(void) { return w.state == WPA_CONNECTED; }
int wpa_failed(void) { return w.state == WPA_ERROR; }
const char* wpa_state_name(void) { return _names[w.state]; }
const char* wpa_error(void) { return w.err ? w.err : "none"; }

void wpa_status(char* out, int n) {
	snprintf(out, (size_t)n, "wpa=%s err=%s msg=%u bad=%u mic_err=%u",
			wpa_state_name(), wpa_error(), w.messages, w.bad, w.mic_err);
}

void wpa_reset(void) {
	memset(&w, 0, sizeof(w));
}
