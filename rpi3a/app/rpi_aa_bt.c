#define _DEFAULT_SOURCE
#include "rpi_aa_bt.h"

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

/* Linux kernel Bluetooth RFCOMM socket definitions (no libbluetooth-dev needed). */
#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#ifndef BTPROTO_RFCOMM
#define BTPROTO_RFCOMM 3
#endif

typedef struct {
    uint8_t b[6];
} rpi_bdaddr_t;

struct rpi_sockaddr_rc {
    sa_family_t  rc_family;
    rpi_bdaddr_t rc_bdaddr;
    uint8_t      rc_channel;
};

/* Android Auto Wireless BT RFCOMM protocol constants (UUID 4de17a00-52cb-11e6-bdf4-0800200c9a66) */
#define AA_BT_RFCOMM_CHANNEL     8
#define AA_BT_MSG_WIFI_START_REQ 1
#define AA_BT_MSG_WIFI_INFO_REQ  2
#define AA_BT_MSG_WIFI_INFO_RESP 3
#define AA_BT_MSG_WIFI_VER_REQ   4
#define AA_BT_MSG_WIFI_VER_RESP  5
#define AA_BT_MSG_WIFI_STATUS    6
#define AA_BT_MSG_WIFI_START_RSP 7

#define AA_WIFI_CONF_PATH "/etc/vesc-display/aa-wifi.conf"

static volatile bool s_running = false;
static pthread_t     s_tid;
static bool          s_started = false;
static char          s_status[160] = "BT RFCOMM: initializing...";

static char     s_ssid[64]  = "SuperVESC-AA";
static char     s_psk[64]   = "12345678";
static char     s_ip[32]    = "192.168.4.1";
static uint16_t s_port      = 5288;

static void set_status(const char *msg)
{
    snprintf(s_status, sizeof(s_status), "%s", msg);
    fprintf(stderr, "rpi_aa_bt: %s\n", s_status);
}

static void load_wifi_conf(void)
{
    FILE *f = fopen(AA_WIFI_CONF_PATH, "r");
    if (!f) return;

    char line[160];
    while (fgets(line, sizeof(line), f)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        if (line[0] == '#' || line[0] == '\0') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;
        if (strcmp(k, "SSID") == 0 && *v)      snprintf(s_ssid, sizeof(s_ssid), "%s", v);
        else if (strcmp(k, "PSK") == 0 && *v)  snprintf(s_psk, sizeof(s_psk), "%s", v);
        else if (strcmp(k, "IP") == 0 && *v)   snprintf(s_ip, sizeof(s_ip), "%s", v);
        else if (strcmp(k, "PORT") == 0 && *v) s_port = (uint16_t)atoi(v);
    }
    fclose(f);
}

static void read_wlan0_bssid(char *out, size_t sz)
{
    snprintf(out, sz, "b8:27:eb:00:00:01");
    FILE *f = fopen("/sys/class/net/wlan0/address", "r");
    if (!f) return;
    if (fgets(out, (int)sz, f)) {
        size_t n = strlen(out);
        while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
    }
    fclose(f);
}

/* Minimal protobuf encoder helpers for AA Wireless BT messages */
static size_t pb_put_varint(uint8_t *dst, uint64_t val)
{
    size_t n = 0;
    do {
        uint8_t b = (uint8_t)(val & 0x7F);
        val >>= 7;
        if (val) b |= 0x80;
        dst[n++] = b;
    } while (val);
    return n;
}

static size_t pb_put_string(uint8_t *dst, uint32_t field_num, const char *str)
{
    size_t len = strlen(str);
    size_t n = 0;
    n += pb_put_varint(dst + n, ((uint64_t)field_num << 3) | 2U); /* wire type 2: bytes/string */
    n += pb_put_varint(dst + n, (uint64_t)len);
    memcpy(dst + n, str, len);
    return n + len;
}

static size_t pb_put_int32(uint8_t *dst, uint32_t field_num, int32_t val)
{
    size_t n = 0;
    n += pb_put_varint(dst + n, ((uint64_t)field_num << 3) | 0U); /* wire type 0: varint */
    n += pb_put_varint(dst + n, (uint64_t)(uint32_t)val);
    return n;
}

static bool send_rfcomm_msg(int fd, uint16_t msg_id, const uint8_t *payload, size_t len)
{
    uint8_t hdr[4];
    hdr[0] = (uint8_t)((len >> 8) & 0xFF);
    hdr[1] = (uint8_t)(len & 0xFF);
    hdr[2] = (uint8_t)((msg_id >> 8) & 0xFF);
    hdr[3] = (uint8_t)(msg_id & 0xFF);

    if (write(fd, hdr, 4) != 4) return false;
    if (len > 0 && write(fd, payload, len) != (ssize_t)len) return false;
    return true;
}

static bool read_exact(int fd, uint8_t *buf, size_t len)
{
    size_t got = 0;
    while (got < len && s_running) {
        struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        int r = select(fd + 1, &rfds, NULL, NULL, &tv);
        if (r < 0) return false;
        if (r == 0) continue;
        ssize_t n = read(fd, buf + got, len - got);
        if (n <= 0) return false;
        got += (size_t)n;
    }
    return got == len;
}

static void send_wifi_start_request(int fd)
{
    uint8_t pb[128];
    size_t n = 0;
    n += pb_put_string(pb + n, 1, s_ip);
    n += pb_put_int32(pb + n, 2, (int32_t)s_port);
    send_rfcomm_msg(fd, AA_BT_MSG_WIFI_START_REQ, pb, n);
    fprintf(stderr, "rpi_aa_bt: sent WIFI_START_REQUEST (%s:%u)\n", s_ip, s_port);
}

static void send_wifi_info_response(int fd)
{
    char bssid[32];
    read_wlan0_bssid(bssid, sizeof(bssid));

    uint8_t pb[256];
    size_t n = 0;
    n += pb_put_string(pb + n, 1, s_ssid);
    n += pb_put_string(pb + n, 2, s_psk);
    n += pb_put_string(pb + n, 3, bssid);
    n += pb_put_int32(pb + n, 4, 8); /* SecurityMode::WPA2_PERSONAL */
    n += pb_put_int32(pb + n, 5, 0); /* AccessPointType::STATIC */
    send_rfcomm_msg(fd, AA_BT_MSG_WIFI_INFO_RESP, pb, n);
    fprintf(stderr, "rpi_aa_bt: sent WIFI_INFO_RESPONSE (ssid=%s bssid=%s)\n", s_ssid, bssid);
}

static void handle_bt_client(int cfd)
{
    set_status("BT RFCOMM: phone connected, sending WiFi credentials...");
    send_wifi_start_request(cfd);

    while (s_running) {
        uint8_t hdr[4];
        if (!read_exact(cfd, hdr, 4)) break;
        uint16_t plen   = (uint16_t)((hdr[0] << 8) | hdr[1]);
        uint16_t msg_id = (uint16_t)((hdr[2] << 8) | hdr[3]);

        uint8_t payload[512];
        if (plen > sizeof(payload)) break;
        if (plen > 0 && !read_exact(cfd, payload, plen)) break;

        fprintf(stderr, "rpi_aa_bt: rx msg_id=%u len=%u\n", msg_id, plen);
        switch (msg_id) {
        case AA_BT_MSG_WIFI_INFO_REQ:
            send_wifi_info_response(cfd);
            set_status("BT RFCOMM: WiFi credentials sent to phone");
            break;
        case AA_BT_MSG_WIFI_VER_REQ: {
            uint8_t ver[16];
            size_t vn = 0;
            vn += pb_put_int32(ver + vn, 1, 1);
            vn += pb_put_int32(ver + vn, 2, 0);
            send_rfcomm_msg(cfd, AA_BT_MSG_WIFI_VER_RESP, ver, vn);
            break;
        }
        case AA_BT_MSG_WIFI_START_RSP:
            set_status("BT RFCOMM: phone acknowledged WiFi start");
            break;
        case AA_BT_MSG_WIFI_STATUS:
            set_status("BT RFCOMM: phone reported WiFi connect status");
            break;
        default:
            break;
        }
    }

    close(cfd);
    set_status("BT RFCOMM: listening on ch 8");
}

static void *bt_thread(void *arg)
{
    (void)arg;
    load_wifi_conf();

    int lfd = -1;
    while (s_running) {
        if (lfd < 0) {
            int s = socket(AF_BLUETOOTH, SOCK_STREAM, BTPROTO_RFCOMM);
            if (s < 0) {
                set_status("BT RFCOMM: waiting for Bluetooth stack (hci0)...");
                usleep(3000000);
                continue;
            }
            struct rpi_sockaddr_rc addr;
            memset(&addr, 0, sizeof(addr));
            addr.rc_family  = AF_BLUETOOTH;
            addr.rc_channel = AA_BT_RFCOMM_CHANNEL;
            if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(s, 1) < 0) {
                close(s);
                set_status("BT RFCOMM: bind ch 8 waiting for hci0...");
                usleep(3000000);
                continue;
            }
            lfd = s;
            set_status("BT RFCOMM: listening on ch 8 (SSID credentials ready)");
        }

        struct timeval tv = { .tv_sec = 0, .tv_usec = 500000 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(lfd, &rfds);
        int r = select(lfd + 1, &rfds, NULL, NULL, &tv);
        if (r <= 0) continue;

        int cfd = accept(lfd, NULL, NULL);
        if (cfd >= 0) {
            handle_bt_client(cfd);
        }
    }

    if (lfd >= 0) close(lfd);
    return NULL;
}

void rpi_aa_bt_start(void)
{
    if (s_running) return;
    s_running = true;
    if (pthread_create(&s_tid, NULL, bt_thread, NULL) == 0) {
        s_started = true;
    }
}

void rpi_aa_bt_stop(void)
{
    if (!s_running) return;
    s_running = false;
    if (s_started) {
        pthread_join(s_tid, NULL);
        s_started = false;
    }
}

const char *rpi_aa_bt_status(void)
{
    return s_status;
}
