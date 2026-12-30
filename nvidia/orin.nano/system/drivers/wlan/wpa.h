#ifndef __ORIN_WPA_H__
#define __ORIN_WPA_H__

#include <stdint.h>

/* WPA2-PSK / CCMP supplicant: EAPOL-Key 4-way handshake (descriptor
 * version 2, HMAC-SHA1 MIC, RFC 3394 GTK unwrap). */
int  wpa_init(const char* ssid, const char* pass, const uint8_t mac[6],
		const uint8_t bssid[6], const uint8_t* rsn_ie, int rsn_len);
void wpa_receive(const uint8_t* eapol, int len);
void wpa_poll(void);
int  wpa_ready(void);
int  wpa_failed(void);
const char* wpa_state_name(void);
const char* wpa_error(void);
void wpa_status(char* out, int n);
void wpa_reset(void);

#endif
