#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Load saved Wi-Fi client debug settings from /vescfs/wifi-client.conf. */
void rpi_wifi_sta_load(bool *enabled, char *ssid, size_t ssid_cap,
                       char *pass, size_t pass_cap);

/* Save settings and asynchronously apply (STA mode via wpa_supplicant + udhcpc,
 * or restore AA SoftAP via hostapd + dnsmasq when enabled == false). */
void rpi_wifi_sta_apply(bool enabled, const char *ssid, const char *pass);

/* Format live network status & IPv4 addresses (wlan0 + usb0 if up). */
void rpi_wifi_sta_get_status(char *out, size_t cap);

#ifdef __cplusplus
}
#endif
