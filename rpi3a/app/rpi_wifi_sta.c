#define _DEFAULT_SOURCE
#include "rpi_wifi_sta.h"

#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define WIFI_STA_CONF_PATH  "/vescfs/wifi-client.conf"
#define WPA_STA_TMP_CONF    "/tmp/wpa_supplicant-sta.conf"
#define WPA_SCAN_TMP_CONF   "/tmp/wpa_supplicant-scan.conf"
#define MAX_SCAN_APS        16

static pthread_mutex_t s_mtx = PTHREAD_MUTEX_INITIALIZER;
static bool s_enabled = false;
static bool s_applying = false;
static bool s_scanning = false;
static char s_ssid[65] = "";
static char s_pass[65] = "";
static char s_wpa_state[48] = "";
static rpi_wifi_ap_t s_scan_aps[MAX_SCAN_APS];
static int s_scan_count = 0;

static bool get_iface_ipv4(const char *ifname, char *out, size_t cap)
{
    if (!ifname || !out || cap < 16) return false;
    out[0] = '\0';
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    bool ok = false;
    if (ioctl(fd, SIOCGIFADDR, &ifr) == 0) {
        struct sockaddr_in *sin = (struct sockaddr_in *)&ifr.ifr_addr;
        if (inet_ntop(AF_INET, &sin->sin_addr, out, (socklen_t)cap) != NULL) {
            ok = true;
        }
    }
    close(fd);
    return ok;
}

static bool s_loaded = false;

static void load_locked(void)
{
    s_loaded = true;
    FILE *f = fopen(WIFI_STA_CONF_PATH, "r");
    if (!f) return;
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
        if (strncmp(line, "ENABLE=", 7) == 0) {
            s_enabled = (line[7] == '1');
        } else if (strncmp(line, "SSID=", 5) == 0) {
            snprintf(s_ssid, sizeof(s_ssid), "%s", line + 5);
        } else if (strncmp(line, "PASS=", 5) == 0) {
            snprintf(s_pass, sizeof(s_pass), "%s", line + 5);
        }
    }
    fclose(f);
}

void rpi_wifi_sta_load(bool *enabled, char *ssid, size_t ssid_cap,
                       char *pass, size_t pass_cap)
{
    pthread_mutex_lock(&s_mtx);
    load_locked();
    if (enabled) *enabled = s_enabled;
    if (ssid && ssid_cap > 0) snprintf(ssid, ssid_cap, "%s", s_ssid);
    if (pass && pass_cap > 0) snprintf(pass, pass_cap, "%s", s_pass);
    pthread_mutex_unlock(&s_mtx);
}

static void save_locked(void)
{
    mkdir("/vescfs", 0755);
    FILE *f = fopen(WIFI_STA_CONF_PATH, "w");
    if (!f) return;
    fprintf(f, "ENABLE=%d\nSSID=%s\nPASS=%s\n", s_enabled ? 1 : 0, s_ssid, s_pass);
    fclose(f);
}

static void write_wpa_conf(const char *ssid, const char *pass)
{
    FILE *f = fopen(WPA_STA_TMP_CONF, "w");
    if (!f) return;
    fprintf(f, "country=PL\n");
    fprintf(f, "ctrl_interface=/var/run/wpa_supplicant\n");
    fprintf(f, "update_config=0\n");
    fprintf(f, "network={\n");
    fprintf(f, "    ssid=\"%s\"\n", ssid);
    fprintf(f, "    scan_ssid=1\n");
    fprintf(f, "    ieee80211w=0\n");
    if (pass && pass[0]) {
        fprintf(f, "    key_mgmt=WPA-PSK\n");
        fprintf(f, "    psk=\"%s\"\n", pass);
    } else {
        fprintf(f, "    key_mgmt=NONE\n");
    }
    fprintf(f, "}\n");
    fclose(f);
}

static bool query_wpa_state(char *out, size_t cap)
{
    out[0] = '\0';
    FILE *p = popen("wpa_cli -i wlan0 status 2>/dev/null", "r");
    if (!p) return false;
    char line[160];
    bool found = false;
    while (fgets(line, sizeof(line), p)) {
        if (strncmp(line, "wpa_state=", 10) == 0) {
            char *v = line + 10;
            size_t l = strlen(v);
            while (l > 0 && (v[l - 1] == '\n' || v[l - 1] == '\r')) v[--l] = '\0';
            snprintf(out, cap, "%s", v);
            found = true;
            break;
        }
    }
    pclose(p);
    return found;
}

typedef struct {
    bool enabled;
    char ssid[65];
    char pass[65];
} apply_req_t;

static void *apply_worker(void *arg)
{
    apply_req_t *req = (apply_req_t *)arg;
    fprintf(stderr, "rpi_wifi_sta: applying mode=%s ssid='%s'\n",
            req->enabled ? "CLIENT" : "AP", req->ssid);

    /* Stop any existing Wi-Fi daemons on wlan0 and reset interface cleanly */
    (void)system("killall hostapd dnsmasq wpa_supplicant udhcpc 2>/dev/null || true");
    usleep(300000);
    (void)system("ip link set wlan0 down 2>/dev/null || true");
    (void)system("ip addr flush dev wlan0 2>/dev/null || true");
    usleep(200000);
    (void)system("ip link set wlan0 up 2>/dev/null || true");
    usleep(200000);

    if (req->enabled && req->ssid[0]) {
        /* Pause BT on shared 2.4 GHz BCM43455 antenna during WPA assoc + DHCP so
         * BLE advertising/scanning cannot starve Wi-Fi 2.4 GHz handshake. */
        (void)system("bluetoothctl power off >/dev/null 2>&1 || true");
        usleep(200000);

        write_wpa_conf(req->ssid, req->pass);
        (void)system("rm -rf /var/run/wpa_supplicant 2>/dev/null || true");
        (void)system("wpa_supplicant -B -Dnl80211 -i wlan0 -c " WPA_STA_TMP_CONF " >/var/log/wpa_sta.log 2>&1 || true");

        /* Wait up to 12s for WPA association before requesting DHCP */
        bool associated = false;
        for (int i = 0; i < 24; i++) {
            char st[48] = "";
            if (query_wpa_state(st, sizeof(st))) {
                pthread_mutex_lock(&s_mtx);
                snprintf(s_wpa_state, sizeof(s_wpa_state), "%s", st);
                pthread_mutex_unlock(&s_mtx);
                if (strcmp(st, "COMPLETED") == 0) {
                    associated = true;
                    break;
                }
            }
            usleep(500000);
        }

        fprintf(stderr, "rpi_wifi_sta: association %s (state=%s)\n",
                associated ? "OK" : "TIMEOUT", s_wpa_state);
        if (associated) {
            (void)system("wpa_cli -i wlan0 set power_save 0 >/dev/null 2>&1 || true");
            (void)system("udhcpc -i wlan0 -n -q -t 5 -T 2 >/var/log/udhcpc.log 2>&1 || true");
            (void)system("udhcpc -i wlan0 -b -R >/dev/null 2>&1 || true");
        }
        (void)system("bluetoothctl power on >/dev/null 2>&1 || true");
    } else {
        pthread_mutex_lock(&s_mtx);
        s_wpa_state[0] = '\0';
        pthread_mutex_unlock(&s_mtx);
        /* Restore Android Auto SoftAP on 192.168.4.1/24.
         * Start hostapd BEFORE assigning 192.168.4.1/24 because switching wlan0 from
         * station -> AP mode flushes IPv4 addresses on brcmfmac. Fall back to 2.4 GHz
         * if 5 GHz AP fails to start. */
        if (system("hostapd -B -f /var/log/hostapd.log /etc/hostapd-aa.conf 2>/dev/null") != 0) {
            (void)system("sed -i -e 's/^hw_mode=.*/hw_mode=g/' -e 's/^channel=.*/channel=6/' /etc/hostapd-aa.conf 2>/dev/null || true");
            (void)system("hostapd -B -f /var/log/hostapd.log /etc/hostapd-aa.conf 2>/dev/null || true");
        }
        usleep(400000);
        (void)system("ip link set wlan0 up 2>/dev/null || true");
        (void)system("ip addr flush dev wlan0 2>/dev/null || true");
        (void)system("ip addr add 192.168.4.1/24 dev wlan0 2>/dev/null || true");
        (void)system("dnsmasq -C /etc/dnsmasq-aa.conf 2>/dev/null || true");
    }

    pthread_mutex_lock(&s_mtx);
    s_applying = false;
    pthread_mutex_unlock(&s_mtx);
    free(req);
    return NULL;
}

void rpi_wifi_sta_apply(bool enabled, const char *ssid, const char *pass)
{
    apply_req_t *req = (apply_req_t *)calloc(1, sizeof(*req));
    if (!req) return;

    pthread_mutex_lock(&s_mtx);
    if (s_applying) { pthread_mutex_unlock(&s_mtx); free(req); return; }
    s_enabled = enabled;
    snprintf(s_ssid, sizeof(s_ssid), "%s", ssid ? ssid : "");
    snprintf(s_pass, sizeof(s_pass), "%s", pass ? pass : "");
    s_wpa_state[0] = '\0';
    save_locked();
    s_applying = true;
    req->enabled = s_enabled;
    snprintf(req->ssid, sizeof(req->ssid), "%s", s_ssid);
    snprintf(req->pass, sizeof(req->pass), "%s", s_pass);
    pthread_mutex_unlock(&s_mtx);

    pthread_t tid;
    if (pthread_create(&tid, NULL, apply_worker, req) == 0) {
        pthread_detach(tid);
    } else {
        pthread_mutex_lock(&s_mtx);
        s_applying = false;
        pthread_mutex_unlock(&s_mtx);
        free(req);
    }
}

static int cmp_ap_rssi(const void *a, const void *b)
{
    const rpi_wifi_ap_t *pa = (const rpi_wifi_ap_t *)a;
    const rpi_wifi_ap_t *pb = (const rpi_wifi_ap_t *)b;
    return pb->rssi - pa->rssi; /* strongest signal first */
}

static void *scan_worker(void *arg)
{
    (void)arg;
    fprintf(stderr, "rpi_wifi_sta: starting Wi-Fi scan...\n");

    /* Check if wpa_supplicant is already running; if not, stop hostapd and start a temporary scanner */
    bool started_temp = false;
    char st[48] = "";
    if (!query_wpa_state(st, sizeof(st))) {
        started_temp = true;
        (void)system("killall hostapd dnsmasq 2>/dev/null || true");
        usleep(250000);
        (void)system("ip link set wlan0 down 2>/dev/null || true");
        usleep(150000);
        (void)system("ip link set wlan0 up 2>/dev/null || true");
        FILE *f = fopen(WPA_SCAN_TMP_CONF, "w");
        if (f) {
            fprintf(f, "country=PL\nctrl_interface=/var/run/wpa_supplicant\nupdate_config=0\n");
            fclose(f);
        }
        (void)system("rm -rf /var/run/wpa_supplicant 2>/dev/null || true");
        (void)system("wpa_supplicant -B -Dnl80211 -i wlan0 -c " WPA_SCAN_TMP_CONF " >/dev/null 2>&1 || true");
        usleep(600000);
    }

    (void)system("wpa_cli -i wlan0 scan >/dev/null 2>&1 || true");
    usleep(2600000);

    rpi_wifi_ap_t found[MAX_SCAN_APS];
    int n_found = 0;

    FILE *p = popen("wpa_cli -i wlan0 scan_results 2>/dev/null", "r");
    if (p) {
        char line[256];
        bool first = true;
        while (fgets(line, sizeof(line), p)) {
            if (first) { first = false; continue; } /* skip header */
            size_t l = strlen(line);
            while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';

            /* Format: bssid \t freq \t signal \t flags \t ssid */
            char *t1 = strchr(line, '\t'); if (!t1) continue;
            char *t2 = strchr(t1 + 1, '\t'); if (!t2) continue;
            char *t3 = strchr(t2 + 1, '\t'); if (!t3) continue;
            char *t4 = strchr(t3 + 1, '\t'); if (!t4) continue;
            *t3 = '\0';
            *t4 = '\0';

            int rssi = atoi(t2 + 1);
            const char *flags = t3 + 1;
            const char *ssid = t4 + 1;
            if (!ssid[0] || ssid[0] == '\\') continue; /* skip hidden/escaped empty SSIDs */

            bool secured = (strstr(flags, "WPA") != NULL || strstr(flags, "WEP") != NULL);

            /* Deduplicate by SSID, keeping strongest RSSI */
            int dup = -1;
            for (int i = 0; i < n_found; i++) {
                if (strcmp(found[i].ssid, ssid) == 0) {
                    dup = i;
                    break;
                }
            }
            if (dup >= 0) {
                if (rssi > found[dup].rssi) found[dup].rssi = rssi;
            } else if (n_found < MAX_SCAN_APS) {
                snprintf(found[n_found].ssid, sizeof(found[n_found].ssid), "%s", ssid);
                found[n_found].rssi = rssi;
                found[n_found].secured = secured;
                n_found++;
            }
        }
        pclose(p);
    }

    if (n_found > 1) {
        qsort(found, (size_t)n_found, sizeof(found[0]), cmp_ap_rssi);
    }

    /* If we temporarily stopped SoftAP just to scan and client mode is off, restore SoftAP */
    bool restore_ap = false;
    pthread_mutex_lock(&s_mtx);
    memcpy(s_scan_aps, found, (size_t)n_found * sizeof(found[0]));
    s_scan_count = n_found;
    restore_ap = (started_temp && !s_enabled && !s_applying);
    s_scanning = false;
    pthread_mutex_unlock(&s_mtx);

    if (restore_ap) {
        (void)system("killall wpa_supplicant 2>/dev/null || true");
        usleep(200000);
        (void)system("ip addr flush dev wlan0 2>/dev/null || true");
        (void)system("ip addr add 192.168.4.1/24 dev wlan0 2>/dev/null || true");
        (void)system("hostapd -B -f /var/log/hostapd.log /etc/hostapd-aa.conf 2>/dev/null || true");
        (void)system("dnsmasq -C /etc/dnsmasq-aa.conf 2>/dev/null || true");
    }

    fprintf(stderr, "rpi_wifi_sta: scan done, %d networks found\n", n_found);
    return NULL;
}

void rpi_wifi_sta_start_scan(void)
{
    pthread_mutex_lock(&s_mtx);
    if (s_scanning) {
        pthread_mutex_unlock(&s_mtx);
        return;
    }
    s_scanning = true;
    pthread_mutex_unlock(&s_mtx);

    pthread_t tid;
    if (pthread_create(&tid, NULL, scan_worker, NULL) == 0) {
        pthread_detach(tid);
    } else {
        pthread_mutex_lock(&s_mtx);
        s_scanning = false;
        pthread_mutex_unlock(&s_mtx);
    }
}

bool rpi_wifi_sta_is_scanning(void)
{
    pthread_mutex_lock(&s_mtx);
    bool sc = s_scanning;
    pthread_mutex_unlock(&s_mtx);
    return sc;
}

int rpi_wifi_sta_get_scan_results(rpi_wifi_ap_t *out, int max_out)
{
    if (!out || max_out <= 0) return 0;
    pthread_mutex_lock(&s_mtx);
    int n = s_scan_count < max_out ? s_scan_count : max_out;
    memcpy(out, s_scan_aps, (size_t)n * sizeof(out[0]));
    pthread_mutex_unlock(&s_mtx);
    return n;
}

bool rpi_wifi_sta_is_enabled(void)
{
    pthread_mutex_lock(&s_mtx);
    if (!s_loaded) load_locked();
    bool en = s_enabled;
    pthread_mutex_unlock(&s_mtx);
    return en;
}

void rpi_wifi_sta_request_aa(void)
{
    char ssid[65], pass[65];
    pthread_mutex_lock(&s_mtx);
    if (!s_loaded) load_locked();
    bool busy = s_applying;
    snprintf(ssid, sizeof(ssid), "%s", s_ssid);
    snprintf(pass, sizeof(pass), "%s", s_pass);
    pthread_mutex_unlock(&s_mtx);
    if (!busy && !rpi_wifi_sta_aa_ready()) rpi_wifi_sta_apply(false, ssid, pass);
    memset(pass, 0, sizeof(pass));
}

bool rpi_wifi_sta_aa_ready(void)
{
    pthread_mutex_lock(&s_mtx);
    if (!s_loaded) load_locked();
    bool ready = !s_enabled && !s_applying;
    pthread_mutex_unlock(&s_mtx);
    char ip[32];
    return ready && get_iface_ipv4("wlan0", ip, sizeof(ip)) && strcmp(ip, "192.168.4.1") == 0;
}

void rpi_wifi_sta_get_status(char *out, size_t cap)
{
    if (!out || cap == 0) return;

    bool en = false, busy = false;
    char ssid[65] = "";
    char wst[48] = "";
    pthread_mutex_lock(&s_mtx);
    en = s_enabled;
    busy = s_applying;
    snprintf(ssid, sizeof(ssid), "%s", s_ssid);
    snprintf(wst, sizeof(wst), "%s", s_wpa_state);
    pthread_mutex_unlock(&s_mtx);

    char wlan_ip[32] = "";
    char eth_ip[32] = "";
    char usb_ip[32] = "";
    bool has_wlan = get_iface_ipv4("wlan0", wlan_ip, sizeof(wlan_ip));
    bool has_eth  = get_iface_ipv4("eth0",  eth_ip,  sizeof(eth_ip));
    bool has_usb  = get_iface_ipv4("usb0",  usb_ip,  sizeof(usb_ip));

    char extra[64] = "";
    if (has_eth) {
        snprintf(extra, sizeof(extra), " | ETH: %s", eth_ip);
    } else if (has_usb) {
        snprintf(extra, sizeof(extra), " | USB: %s", usb_ip);
    }

    if (busy) {
        if (en && wst[0]) {
            snprintf(out, cap, "Wi-Fi: %s...%s", wst, extra);
        } else {
            snprintf(out, cap, "Wi-Fi: switching to %s...%s", en ? "Client" : "AP", extra);
        }
    } else if (en) {
        if (has_wlan && strcmp(wlan_ip, "192.168.4.1") != 0) {
            snprintf(out, cap, "Wi-Fi IP: %s%s", wlan_ip, extra);
        } else if (wst[0] && strcmp(wst, "COMPLETED") != 0) {
            snprintf(out, cap, "Wi-Fi: %s (%s)%s", wst, ssid[0] ? ssid : "?", extra);
        } else {
            snprintf(out, cap, "Connecting '%s'...%s", ssid[0] ? ssid : "?", extra);
        }
    } else {
        snprintf(out, cap, "AP: %s%s", has_wlan ? wlan_ip : "192.168.4.1", extra);
    }
}
