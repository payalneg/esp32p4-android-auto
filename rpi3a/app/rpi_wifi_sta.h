#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char ssid[65];
    int  rssi;
    bool secured;
} rpi_wifi_ap_t;

/* Load saved Wi-Fi client debug settings from /vescfs/wifi-client.conf. */
void rpi_wifi_sta_load(bool *enabled, char *ssid, size_t ssid_cap,
                       char *pass, size_t pass_cap);

/* Save settings and asynchronously apply (STA mode via wpa_supplicant + udhcpc,
 * or restore AA SoftAP via hostapd + dnsmasq when enabled == false). */
void rpi_wifi_sta_apply(bool enabled, const char *ssid, const char *pass);

/* Format live network status & IPv4 addresses (wlan0 + eth0 + usb0 if up). */
void rpi_wifi_sta_get_status(char *out, size_t cap);

/* Returns true when Wi-Fi Client (Debug) mode is enabled (AA SoftAP is inactive). */
bool rpi_wifi_sta_is_enabled(void);
/* Switch to projection AP, preserving saved client credentials. */
void rpi_wifi_sta_request_aa(void);
/* True only after AP setup finishes and its network is ready. */
bool rpi_wifi_sta_aa_ready(void);

/* Asynchronous Wi-Fi AP scan via wpa_supplicant / wpa_cli. */
void rpi_wifi_sta_start_scan(void);
bool rpi_wifi_sta_is_scanning(void);
int  rpi_wifi_sta_get_scan_results(rpi_wifi_ap_t *out, int max_out);

#ifdef __cplusplus
}
#endif
