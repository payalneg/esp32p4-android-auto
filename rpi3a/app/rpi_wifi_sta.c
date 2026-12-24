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

#define WIFI_STA_CONF_PATH "/vescfs/wifi-client.conf"
#define WPA_STA_TMP_CONF   "/tmp/wpa_supplicant-sta.conf"

static pthread_mutex_t s_mtx = PTHREAD_MUTEX_INITIALIZER;
static bool s_enabled = false;
static bool s_applying = false;
static char s_ssid[65] = "";
static char s_pass[65] = "";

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

static void load_locked(void)
{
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
    fprintf(f, "ctrl_interface=/var/run/wpa_supplicant\n");
    fprintf(f, "update_config=0\n");
    fprintf(f, "network={\n");
    fprintf(f, "    ssid=\"%s\"\n", ssid);
    if (pass && pass[0]) {
        fprintf(f, "    psk=\"%s\"\n", pass);
    } else {
        fprintf(f, "    key_mgmt=NONE\n");
    }
    fprintf(f, "}\n");
    fclose(f);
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

    /* Stop any existing Wi-Fi daemons on wlan0 */
    (void)system("killall hostapd dnsmasq wpa_supplicant udhcpc 2>/dev/null || true");
    usleep(300000);
    (void)system("ip addr flush dev wlan0 2>/dev/null || true");
    (void)system("ip link set wlan0 up 2>/dev/null || true");

    if (req->enabled && req->ssid[0]) {
        write_wpa_conf(req->ssid, req->pass);
        (void)system("wpa_supplicant -B -i wlan0 -c " WPA_STA_TMP_CONF " >/var/log/wpa_sta.log 2>&1 || true");
        (void)system("udhcpc -i wlan0 -b -q >/var/log/udhcpc.log 2>&1 || true");
    } else {
        /* Restore Android Auto SoftAP on 192.168.4.1/24 */
        (void)system("ip addr add 192.168.4.1/24 dev wlan0 2>/dev/null || true");
        (void)system("hostapd -B -f /var/log/hostapd.log /etc/hostapd-aa.conf 2>/dev/null || true");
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
    s_enabled = enabled;
    snprintf(s_ssid, sizeof(s_ssid), "%s", ssid ? ssid : "");
    snprintf(s_pass, sizeof(s_pass), "%s", pass ? pass : "");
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

void rpi_wifi_sta_get_status(char *out, size_t cap)
{
    if (!out || cap == 0) return;

    bool en = false, busy = false;
    char ssid[65] = "";
    pthread_mutex_lock(&s_mtx);
    en = s_enabled;
    busy = s_applying;
    snprintf(ssid, sizeof(ssid), "%s", s_ssid);
    pthread_mutex_unlock(&s_mtx);

    char wlan_ip[32] = "";
    char usb_ip[32] = "";
    bool has_wlan = get_iface_ipv4("wlan0", wlan_ip, sizeof(wlan_ip));
    bool has_usb  = get_iface_ipv4("usb0",  usb_ip,  sizeof(usb_ip));

    if (busy) {
        snprintf(out, cap, "Wi-Fi: switching to %s...", en ? "Client" : "AP");
    } else if (en) {
        if (has_wlan && strcmp(wlan_ip, "192.168.4.1") != 0) {
            if (has_usb) {
                snprintf(out, cap, "Wi-Fi IP: %s  |  USB: %s", wlan_ip, usb_ip);
            } else {
                snprintf(out, cap, "Wi-Fi IP: %s  (%s)", wlan_ip, ssid);
            }
        } else {
            snprintf(out, cap, "Connecting to '%s'...", ssid[0] ? ssid : "?");
        }
    } else {
        if (has_usb) {
            snprintf(out, cap, "AP Mode: %s  |  USB: %s",
                     has_wlan ? wlan_ip : "192.168.4.1", usb_ip);
        } else {
            snprintf(out, cap, "AP Mode IP: %s", has_wlan ? wlan_ip : "192.168.4.1");
        }
    }
}
