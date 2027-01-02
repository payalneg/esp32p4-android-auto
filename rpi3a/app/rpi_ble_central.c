/*
 * rpi_ble_central.c — Real BlueZ D-Bus BLE Central client for RPi 3A+
 *
 * Implements:
 *   - JK-BMS battery monitor (service 0xFFE0 / char 0xFFE1, 300-byte JK02 24S/32S & JK04)
 *   - VESC over BLE (Nordic UART Service 6E400001 / RX 0002 / TX 0003, framed VESC packets)
 *   - BLE Cadence / PAS (service cad00001) & Wheel Speed (CSC 0x1816) discovery
 *
 * Uses a dedicated private System D-Bus connection on a background pthread so
 * scanning, connecting, polling and GATT notifications never block LVGL or the
 * BLE Peripheral GATT server (rpi_ble_gatt.c).
 */
#define _DEFAULT_SOURCE
#include "rpi_ble_central.h"
#include "rpi_ble_poll.h"
#include "rpi_tick.h"
#include "rpi_vesc.h"
#include "settings_wrapper.h"
#include "pal_capabilities.h"
#include "vesc_can/vesc_io_data.h"
#include "vesc_can/vesc_lisp_panel.h"
#include "vesc_can/crc.h"

extern bool vct_busy(void);
extern bool vesc_lisp_code_busy(void);

#include "ble_cadence_client.h"
#include "ble_speed_client.h"
#include "ble_vesc_client.h"
#include "bms_battery.h"
#include "vesc_ble_link.h"

#include <ctype.h>
#ifndef RPI_UNIT_TEST
#include <dbus/dbus.h>
#include "rpi_ble_ready.h"
#ifdef TF811_PORT
#include <bluetooth/bluetooth.h>
#include <bluetooth/hci.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#endif
#endif
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <time.h>

#define ADAPTER_PATH     "/org/bluez/hci0"
#define CENTRAL_CONF     "/vescfs/ble_central.conf"

#define JK_SVC_SUB       "0000ffe0"
#define JK_CHR_SUB       "0000ffe1"
#define NUS_SVC_SUB      "6e400001"
#define NUS_RX_SUB       "6e400002"
#define NUS_TX_SUB       "6e400003"
#define PAS_SVC_SUB      "cad00001"
#define PAS_RPM_CHR_SUB  "cad00002"
#define CSC_SVC_SUB      "00001816"

#define JK_FRAME_SIZE    300
#define JK_TYPE_CELL     0x02
#define JK_TYPE_DEVINFO  0x03

#define COMM_GET_VALUES                 4
#define COMM_FORWARD_CAN                34
#define COMM_GET_VALUES_SETUP_SELECTIVE 51

/* Outgoing VESC BLE framed packet queue (for Config / LISP / IO / PAS over BLE) */
#define BLE_VESC_TX_Q_CAP 8
#define BLE_VESC_TX_MAX   620
typedef struct {
    uint8_t  data[BLE_VESC_TX_MAX];
    uint16_t len;
} ble_vesc_tx_item_t;
static ble_vesc_tx_item_t s_ble_tx_q[BLE_VESC_TX_Q_CAP];
static int                s_ble_tx_head = 0, s_ble_tx_tail = 0;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t       s_tid;
static volatile bool   s_running = false;
static bool            s_started = false;

/* Scan state */
enum {
    SCAN_NONE = 0,
    SCAN_BMS  = 1 << 0,
    SCAN_VESC = 1 << 1,
    SCAN_PAS  = 1 << 2,
    SCAN_SPD  = 1 << 3,
};

static uint32_t s_scan_mask = 0;
static uint32_t s_scan_deadline_ms = 0;
static bool     s_discovery_active = false;

static bms_scan_cb_t         s_bms_scan_cb = NULL;
static ble_vesc_scan_cb_t    s_vesc_scan_cb = NULL;
static ble_cadence_scan_cb_t s_pas_scan_cb = NULL;
static ble_speed_scan_cb_t   s_spd_scan_cb = NULL;

/* Bound device state */
typedef struct {
    bool     bound;
    uint8_t  addr[6];
    uint8_t  addr_type;
    char     mac_str[18];      /* "AA:BB:CC:DD:EE:FF" */
    char     dev_path[96];     /* "/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF" */
    char     rx_chr_path[128]; /* write characteristic path */
    char     tx_chr_path[128]; /* notify characteristic path */
    bool     connected;
    bool     subscribed;
    bool     need_disconnect;
    uint8_t  fail_streak;
    uint32_t last_try_ms;
    uint32_t last_poll_ms;
    uint32_t last_rx_ms;
    uint32_t reconnects;
    uint32_t requests;
    uint32_t replies;
    bool     devinfo_sent;
    vesc_poll_t poll;            /* used only for the VESC peer */
} ble_peer_t;

static ble_peer_t s_bms;
static ble_peer_t s_vesc;
static ble_peer_t s_pas;
static ble_peer_t s_spd;
static bms_telem_t s_bms_telem;
static int16_t    s_pas_centi_rpm = 0;

/* CSC wheel-speed state (0x1816 / 0x2A5B) */
#define CSC_CHR_SUB "00002a5b"
static bool     s_spd_have_prev = false;
static uint32_t s_spd_prev_revs = 0;
static uint16_t s_spd_prev_t1024 = 0;
static uint64_t s_spd_total_revs = 0;
static uint16_t s_spd_last_d_revs = 0;
static uint16_t s_spd_last_d_1024 = 0;
static uint32_t s_spd_rev_rx_ms = 0;

/* JK-BMS 300-byte reassembly */
static uint8_t s_jk_buf[640];
static size_t  s_jk_len = 0;

/* VESC BLE packet reassembly */
static uint8_t  s_vesc_rx[2048];
static size_t   s_vesc_rx_len = 0;
static uint32_t s_vesc_rx_byte_ms = 0;

/* ---------------- MAC & Config helpers ---------------- */

static void addr_to_mac(const uint8_t addr[6], char out[18])
{
    /* NimBLE native addr is little-endian: addr[5] is MSB */
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
             addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);
}

static bool mac_to_addr(const char *mac, uint8_t out[6])
{
    unsigned b[6];
    if (!mac || sscanf(mac, "%x:%x:%x:%x:%x:%x",
                       &b[5], &b[4], &b[3], &b[2], &b[1], &b[0]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) out[i] = (uint8_t)b[i];
    return true;
}

static void mac_to_dev_path(const char *mac, char out[96])
{
    char u[18];
    size_t i;
    for (i = 0; i < 17 && mac[i]; i++) {
        u[i] = (mac[i] == ':') ? '_' : (char)toupper((unsigned char)mac[i]);
    }
    u[i] = '\0';
    snprintf(out, 96, "%s/dev_%s", ADAPTER_PATH, u);
}

static void save_bindings_locked(void)
{
    FILE *f = fopen(CENTRAL_CONF ".tmp", "w");
    if (!f) return;
    if (s_bms.bound) {
        fprintf(f, "bms_mac=%s\nbms_type=%u\n", s_bms.mac_str, (unsigned)s_bms.addr_type);
    }
    if (s_vesc.bound) {
        fprintf(f, "vesc_mac=%s\nvesc_type=%u\n", s_vesc.mac_str, (unsigned)s_vesc.addr_type);
    }
    if (s_pas.bound) {
        fprintf(f, "pas_mac=%s\npas_type=%u\n", s_pas.mac_str, (unsigned)s_pas.addr_type);
    }
    if (s_spd.bound) {
        fprintf(f, "spd_mac=%s\nspd_type=%u\n", s_spd.mac_str, (unsigned)s_spd.addr_type);
    }
    fclose(f);
    rename(CENTRAL_CONF ".tmp", CENTRAL_CONF);
}

static void load_bindings_locked(void)
{
    FILE *f = fopen(CENTRAL_CONF, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (strncmp(line, "bms_mac=", 8) == 0) {
            if (mac_to_addr(line + 8, s_bms.addr)) {
                s_bms.bound = true;
                addr_to_mac(s_bms.addr, s_bms.mac_str);
                mac_to_dev_path(s_bms.mac_str, s_bms.dev_path);
            }
        } else if (strncmp(line, "bms_type=", 9) == 0) {
            s_bms.addr_type = (uint8_t)atoi(line + 9);
        } else if (strncmp(line, "vesc_mac=", 9) == 0) {
            if (mac_to_addr(line + 9, s_vesc.addr)) {
                s_vesc.bound = true;
                addr_to_mac(s_vesc.addr, s_vesc.mac_str);
                mac_to_dev_path(s_vesc.mac_str, s_vesc.dev_path);
            }
        } else if (strncmp(line, "vesc_type=", 10) == 0) {
            s_vesc.addr_type = (uint8_t)atoi(line + 10);
        } else if (strncmp(line, "pas_mac=", 8) == 0) {
            if (mac_to_addr(line + 8, s_pas.addr)) {
                s_pas.bound = true;
                addr_to_mac(s_pas.addr, s_pas.mac_str);
                mac_to_dev_path(s_pas.mac_str, s_pas.dev_path);
            }
        } else if (strncmp(line, "pas_type=", 9) == 0) {
            s_pas.addr_type = (uint8_t)atoi(line + 9);
        } else if (strncmp(line, "spd_mac=", 8) == 0) {
            if (mac_to_addr(line + 8, s_spd.addr)) {
                s_spd.bound = true;
                addr_to_mac(s_spd.addr, s_spd.mac_str);
                mac_to_dev_path(s_spd.mac_str, s_spd.dev_path);
            }
        } else if (strncmp(line, "spd_type=", 9) == 0) {
            s_spd.addr_type = (uint8_t)atoi(line + 9);
        }
    }
    fclose(f);
}

static bool ci_contains(const char *hay, const char *needle)
{
    if (!hay || !needle || !*needle) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

/* ---------------- JK-BMS frame parser (ported 1:1 from main/ble_bms_client.c) ---------------- */

static uint16_t rd_u16(const uint8_t *p, int off)
{
    return (uint16_t)(p[off] | ((uint16_t)p[off + 1] << 8));
}
static int16_t rd_i16(const uint8_t *p, int off) { return (int16_t)rd_u16(p, off); }
static uint32_t rd_u32(const uint8_t *p, int off)
{
    return (uint32_t)p[off] | ((uint32_t)p[off + 1] << 8) |
           ((uint32_t)p[off + 2] << 16) | ((uint32_t)p[off + 3] << 24);
}
static int32_t rd_i32(const uint8_t *p, int off) { return (int32_t)rd_u32(p, off); }
static float rd_f32(const uint8_t *p, int off)
{
    uint32_t u = rd_u32(p, off);
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}
static float plaus(float v, float lo, float hi) { return (v >= lo && v <= hi) ? v : NAN; }
static int iabs_i(int v) { return v < 0 ? -v : v; }

static bool jk_layout_matches(const uint8_t *d, int cells, int mask_off,
                              int avg_off, int delta_off, int *score)
{
    int count = __builtin_popcount(rd_u32(d, mask_off));
    if (count < 1 || count > cells) return false;
    int avg = rd_u16(d, avg_off);
    int delta = rd_u16(d, delta_off);
    if (avg < 1000 || avg > 5000 || delta > 2000) return false;
    int live = 0, sum = 0, vmin = 10000, vmax = 0;
    for (int i = 0; i < cells; i++) {
        int v = rd_u16(d, 6 + i * 2);
        if (v >= 1000 && v <= 5000) {
            live++;
            sum += v;
            if (v < vmin) vmin = v;
            if (v > vmax) vmax = v;
        }
    }
    if (live != count) return false;
    int mean = sum / live;
    if (iabs_i(avg - mean) > 20) return false;
    if (iabs_i((vmax - vmin) - delta) > 20) return false;
    *score = iabs_i(avg - mean);
    return true;
}

static bool jk_layout_count_matches(const uint8_t *d, int cells, int mask_off)
{
    int count = __builtin_popcount(rd_u32(d, mask_off));
    if (count < 1 || count > cells) return false;
    int live = 0;
    for (int i = 0; i < cells; i++) {
        int v = rd_u16(d, 6 + i * 2);
        if (v >= 1000 && v <= 5000) live++;
    }
    return live == count;
}

static void jk_parse_cell_info(const uint8_t *d)
{
    uint16_t mv0 = rd_u16(d, 6);
    if (!(mv0 >= 1000 && mv0 <= 5000)) {
        float vf0 = rd_f32(d, 6);
        if (vf0 >= 1.0f && vf0 <= 5.0f) {
            /* JK04 float frame */
            float cells_v[BMS_BATTERY_MAX_CELLS];
            for (int i = 0; i < BMS_BATTERY_MAX_CELLS; i++) cells_v[i] = NAN;
            float vmin = 100.0f, vmax = -100.0f, voltage = 0.0f;
            int imin = 0, imax = 0, n = 0;
            for (int i = 0; i < 24; i++) {
                float v = rd_f32(d, 6 + i * 4);
                if (!(v > 0.5f && v < 5.0f)) continue;
                cells_v[i] = v;
                voltage += v;
                n++;
                if (v < vmin) { vmin = v; imin = i + 1; }
                if (v > vmax) { vmax = v; imax = i + 1; }
            }
            if (n == 0 || voltage < 1.0f) return;
            pthread_mutex_lock(&s_lock);
            s_bms_telem.soc = NAN;
            s_bms_telem.remaining_ah = NAN;
            s_bms_telem.full_ah = NAN;
            s_bms_telem.voltage = voltage;
            s_bms_telem.current = NAN;
            s_bms_telem.power = NAN;
            s_bms_telem.temp1 = s_bms_telem.temp2 = s_bms_telem.temp_mos = NAN;
            s_bms_telem.cell_min = vmin;
            s_bms_telem.cell_max = vmax;
            s_bms_telem.cell_delta = vmax - vmin;
            s_bms_telem.cell_min_index = imin;
            s_bms_telem.cell_max_index = imax;
            s_bms_telem.cell_count = n;
            memcpy(s_bms_telem.cells, cells_v, sizeof cells_v);
            s_bms_telem.soh = NAN;
            s_bms_telem.balancing = d[220] != 0;
            s_bms_telem.has_data = true;
            s_bms_telem.connected = true;
            s_bms.last_rx_ms = rpi_tick_ms();
            s_bms.replies++;
            pthread_mutex_unlock(&s_lock);
            return;
        }
    }

    int score24 = 0, score32 = 0;
    bool m24 = jk_layout_matches(d, 24, 54, 58, 60, &score24);
    bool m32 = jk_layout_matches(d, 32, 70, 74, 76, &score32);
    bool is32;
    if (m32 && (!m24 || score32 <= score24)) {
        is32 = true;
    } else if (m24) {
        is32 = false;
    } else {
        bool c24 = jk_layout_count_matches(d, 24, 54);
        bool c32 = jk_layout_count_matches(d, 32, 70);
        if (c32 && !c24) is32 = true;
        else if (c24 && !c32) is32 = false;
        else is32 = rd_u16(d, 60) > 1000;
    }

    int cells = is32 ? 32 : 24;
    int o = is32 ? 32 : 0;

    float cells_v[BMS_BATTERY_MAX_CELLS];
    for (int i = 0; i < BMS_BATTERY_MAX_CELLS; i++) cells_v[i] = 0.0f;
    float vmin = 100.0f, vmax = -100.0f;
    int imin = 0, imax = 0, n = 0;
    for (int i = 0; i < cells; i++) {
        float v = rd_u16(d, 6 + i * 2) / 1000.0f;
        cells_v[i] = v;
        if (v > 0.05f) {
            n++;
            if (v < vmin) { vmin = v; imin = i + 1; }
            if (v > vmax) { vmax = v; imax = i + 1; }
        }
    }
    if (n == 0) return;

    float voltage = rd_u32(d, 118 + o) / 1000.0f;
    float current = rd_i32(d, 126 + o) / 1000.0f;
    float t1 = rd_i16(d, 130 + o) / 10.0f;
    float t2 = rd_i16(d, 132 + o) / 10.0f;
    float tmos = (is32 ? rd_i16(d, 112 + o) : rd_i16(d, 134 + o)) / 10.0f;
    float soc = d[141 + o];
    float rem = rd_u32(d, 142 + o) / 1000.0f;
    float full = rd_u32(d, 146 + o) / 1000.0f;
    uint32_t cycles = rd_u32(d, 150 + o);
    float soh = d[158 + o];

    if (voltage < 1.0f || voltage > 200.0f) return;
    if (full <= 0.0f || full > 20000.0f) return;

    pthread_mutex_lock(&s_lock);
    s_bms_telem.soc = (soc <= 100.0f) ? soc : NAN;
    s_bms_telem.remaining_ah = rem;
    s_bms_telem.full_ah = full;
    s_bms_telem.voltage = voltage;
    s_bms_telem.current = current;
    s_bms_telem.power = voltage * current;
    s_bms_telem.temp1 = plaus(t1, -60.0f, 150.0f);
    s_bms_telem.temp2 = plaus(t2, -60.0f, 150.0f);
    s_bms_telem.temp_mos = plaus(tmos, -60.0f, 150.0f);
    s_bms_telem.cell_min = vmin;
    s_bms_telem.cell_max = vmax;
    s_bms_telem.cell_delta = vmax - vmin;
    s_bms_telem.cell_min_index = imin;
    s_bms_telem.cell_max_index = imax;
    s_bms_telem.cell_count = n;
    memcpy(s_bms_telem.cells, cells_v, sizeof(float) * (size_t)cells);
    s_bms_telem.cycles = cycles;
    s_bms_telem.soh = (soh > 0 && soh <= 100) ? soh : NAN;
    s_bms_telem.balancing = d[140 + o] != 0;
    s_bms_telem.charging_mos = d[166 + o] != 0;
    s_bms_telem.discharging_mos = d[167 + o] != 0;
    s_bms_telem.heating = d[183 + o] != 0;
    s_bms_telem.has_data = true;
    s_bms_telem.connected = true;
    s_bms.last_rx_ms = rpi_tick_ms();
    if (s_bms.replies == 0) {
        fprintf(stderr, "rpi_ble_central: JK-BMS live: %.0f%% %.2f/%.2fAh %.2fV %.2fA (%dS)\n",
                soc, rem, full, voltage, current, n);
    }
    s_bms.replies++;
    pthread_mutex_unlock(&s_lock);
}

static void jk_parse_devinfo(const uint8_t *d)
{
    char model[sizeof s_bms_telem.model];
    size_t n = 0;
    while (n < sizeof(model) - 1 && d[6 + n] != 0) {
        char c = (char)d[6 + n];
        model[n] = (c >= 32 && c < 127) ? c : '?';
        n++;
    }
    model[n] = '\0';
    bool changed = false;
    pthread_mutex_lock(&s_lock);
    if (model[0] && strcmp(s_bms_telem.model, model) != 0) {
        snprintf(s_bms_telem.model, sizeof s_bms_telem.model, "%s", model);
        changed = true;
    }
    pthread_mutex_unlock(&s_lock);
    if (changed) {
        fprintf(stderr, "rpi_ble_central: JK-BMS model: %s\n", model);
    }
}

static void jk_feed_bytes(const uint8_t *data, size_t len)
{
    if (!data || len == 0) return;
    if (s_jk_len + len > sizeof s_jk_buf) {
        s_jk_len = 0;
        if (len > sizeof s_jk_buf) return;
    }
    memcpy(s_jk_buf + s_jk_len, data, len);
    s_jk_len += len;

    while (s_jk_len >= 4) {
        size_t start = 0;
        while (start + 4 <= s_jk_len &&
               !(s_jk_buf[start] == 0x55 && s_jk_buf[start + 1] == 0xAA &&
                 s_jk_buf[start + 2] == 0xEB && s_jk_buf[start + 3] == 0x90)) {
            start++;
        }
        if (start > 0) {
            memmove(s_jk_buf, s_jk_buf + start, s_jk_len - start);
            s_jk_len -= start;
        }
        if (s_jk_len < JK_FRAME_SIZE) break;

        uint32_t sum = 0;
        for (int i = 0; i < JK_FRAME_SIZE - 1; i++) sum += s_jk_buf[i];
        if ((uint8_t)(sum & 0xFF) == s_jk_buf[JK_FRAME_SIZE - 1]) {
            if (s_jk_buf[4] == JK_TYPE_CELL) {
                jk_parse_cell_info(s_jk_buf);
            } else if (s_jk_buf[4] == JK_TYPE_DEVINFO) {
                jk_parse_devinfo(s_jk_buf);
            }
            memmove(s_jk_buf, s_jk_buf + JK_FRAME_SIZE, s_jk_len - JK_FRAME_SIZE);
            s_jk_len -= JK_FRAME_SIZE;
        } else {
            memmove(s_jk_buf, s_jk_buf + 4, s_jk_len - 4);
            s_jk_len -= 4;
        }
    }
}

/* ---------------- VESC BLE packet framing ---------------- */

static void vesc_ble_feed_bytes(const uint8_t *data, size_t len)
{
    if (!data || len == 0) return;
    uint32_t now_rx = rpi_tick_ms();
    if (s_vesc_rx_len > 0 && (now_rx - s_vesc_rx_byte_ms) > 200U) {
        s_vesc_rx_len = 0;
    }
    s_vesc_rx_byte_ms = now_rx;
    if (s_vesc_rx_len + len > sizeof s_vesc_rx) s_vesc_rx_len = 0;
    if (len > sizeof s_vesc_rx) return;
    memcpy(s_vesc_rx + s_vesc_rx_len, data, len);
    s_vesc_rx_len += len;

    while (s_vesc_rx_len >= 6) {
        size_t hdr = 0, plen = 0;
        if (s_vesc_rx[0] == 2) {
            hdr = 2;
            plen = s_vesc_rx[1];
        } else if (s_vesc_rx[0] == 3) {
            hdr = 3;
            plen = ((size_t)s_vesc_rx[1] << 8) | s_vesc_rx[2];
        } else {
            memmove(s_vesc_rx, s_vesc_rx + 1, --s_vesc_rx_len);
            continue;
        }
        size_t total = hdr + plen + 3;
        if (plen == 0 || total > sizeof s_vesc_rx) {
            memmove(s_vesc_rx, s_vesc_rx + 1, --s_vesc_rx_len);
            continue;
        }
        if (s_vesc_rx_len < total) break;
        if (s_vesc_rx[total - 1] == 3) {
            uint16_t got = ((uint16_t)s_vesc_rx[hdr + plen] << 8) | s_vesc_rx[hdr + plen + 1];
            uint16_t calc = crc16(s_vesc_rx + hdr, (unsigned)plen);
            if (got == calc) {
                pthread_mutex_lock(&s_lock);
                s_vesc.last_rx_ms = rpi_tick_ms();
                s_vesc.replies++;
                vesc_poll_reply(&s_vesc.poll, s_vesc_rx + hdr, plen, s_vesc.last_rx_ms);
                pthread_mutex_unlock(&s_lock);
                rpi_vesc_feed_packet(s_vesc_rx + hdr, (int)plen);
            }
            memmove(s_vesc_rx, s_vesc_rx + total, s_vesc_rx_len - total);
            s_vesc_rx_len -= total;
        } else {
            memmove(s_vesc_rx, s_vesc_rx + 1, --s_vesc_rx_len);
        }
    }
}

#ifndef RPI_UNIT_TEST
/* ---------------- D-Bus helpers ---------------- */

static bool dbus_call_simple_err(DBusConnection *conn, const char *path,
                                 const char *iface, const char *method, int timeout_ms,
                                 char *err_out, size_t err_cap)
{
    if (err_out && err_cap) err_out[0] = '\0';
    DBusMessage *msg = dbus_message_new_method_call("org.bluez", path, iface, method);
    if (!msg) return false;
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *rep = dbus_connection_send_with_reply_and_block(conn, msg, timeout_ms, &err);
    dbus_message_unref(msg);
    if (rep) {
        dbus_message_unref(rep);
        return true;
    }
    if (dbus_error_is_set(&err)) {
        if (err_out && err_cap) {
            snprintf(err_out, err_cap, "%s: %s",
                     err.name ? err.name : "", err.message ? err.message : "");
        }
        dbus_error_free(&err);
    }
    return false;
}

static bool dbus_call_simple(DBusConnection *conn, const char *path,
                             const char *iface, const char *method, int timeout_ms)
{
    return dbus_call_simple_err(conn, path, iface, method, timeout_ms, NULL, 0);
}

static bool dbus_write_chr(DBusConnection *conn, const char *chr_path,
                           const uint8_t *data, size_t len, bool with_resp)
{
    if (!chr_path || !*chr_path) return false;
    DBusMessage *msg = dbus_message_new_method_call(
        "org.bluez", chr_path, "org.bluez.GattCharacteristic1", "WriteValue");
    if (!msg) return false;

    DBusMessageIter iter, arr, opts, entry, var;
    dbus_message_iter_init_append(msg, &iter);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "y", &arr);
    dbus_message_iter_append_fixed_array(&arr, DBUS_TYPE_BYTE, &data, (int)len);
    dbus_message_iter_close_container(&iter, &arr);

    dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &opts);
    const char *k = "type";
    const char *v = with_resp ? "request" : "command";
    dbus_message_iter_open_container(&opts, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(&opts, &entry);
    dbus_message_iter_close_container(&iter, &opts);

    DBusError err;
    dbus_error_init(&err);
    DBusMessage *rep = dbus_connection_send_with_reply_and_block(conn, msg, 1500, &err);
    dbus_message_unref(msg);
    if (rep) {
        dbus_message_unref(rep);
        return true;
    }
    if (dbus_error_is_set(&err)) dbus_error_free(&err);
    return false;
}

static void set_le_discovery_filter(DBusConnection *conn)
{
    DBusMessage *msg = dbus_message_new_method_call(
        "org.bluez", ADAPTER_PATH, "org.bluez.Adapter1", "SetDiscoveryFilter");
    if (!msg) return;
    DBusMessageIter iter, dict, entry, var;
    dbus_message_iter_init_append(msg, &iter);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &dict);

    const char *k1 = "Transport", *v1 = "le";
    dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k1);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v1);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(&dict, &entry);

    const char *k2 = "DuplicateData";
    dbus_bool_t v2 = TRUE;
    dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k2);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &v2);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(&dict, &entry);

    dbus_message_iter_close_container(&iter, &dict);

    DBusError err;
    dbus_error_init(&err);
    DBusMessage *rep = dbus_connection_send_with_reply_and_block(conn, msg, 1500, &err);
    dbus_message_unref(msg);
    if (rep) dbus_message_unref(rep);
    else if (dbus_error_is_set(&err)) dbus_error_free(&err);
}

/* Parse an org.bluez.Device1 property dict and dispatch to active scan callbacks */
static void inspect_device_props(const char *obj_path, DBusMessageIter *props_dict,
                                 bool *out_connected, bool *out_resolved, bool *has_rssi)
{
    char mac[32] = "";
    char name[64] = "";
    uint8_t addr_type = 0;
    int16_t rssi = -70;
    bool has_bms = false, has_vesc = false, has_pas = false, has_csc = false;
    bool connected = false, resolved = false;

    DBusMessageIter it = *props_dict;
    while (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter ent, val;
        const char *key = NULL;
        dbus_message_iter_recurse(&it, &ent);
        dbus_message_iter_get_basic(&ent, &key);
        dbus_message_iter_next(&ent);
        dbus_message_iter_recurse(&ent, &val);
        int vt = dbus_message_iter_get_arg_type(&val);

        if (strcmp(key, "Address") == 0 && vt == DBUS_TYPE_STRING) {
            const char *s = NULL;
            dbus_message_iter_get_basic(&val, &s);
            if (s) snprintf(mac, sizeof mac, "%s", s);
        } else if ((strcmp(key, "Name") == 0 || strcmp(key, "Alias") == 0) && vt == DBUS_TYPE_STRING) {
            const char *s = NULL;
            dbus_message_iter_get_basic(&val, &s);
            if (s && !name[0]) snprintf(name, sizeof name, "%s", s);
        } else if (strcmp(key, "AddressType") == 0 && vt == DBUS_TYPE_STRING) {
            const char *s = NULL;
            dbus_message_iter_get_basic(&val, &s);
            if (s && strcmp(s, "random") == 0) addr_type = 1;
        } else if (strcmp(key, "RSSI") == 0 && vt == DBUS_TYPE_INT16) {
            dbus_message_iter_get_basic(&val, &rssi);
            *has_rssi = true;
        } else if (strcmp(key, "Connected") == 0 && vt == DBUS_TYPE_BOOLEAN) {
            dbus_bool_t b = FALSE;
            dbus_message_iter_get_basic(&val, &b);
            connected = (b != FALSE);
        } else if (strcmp(key, "ServicesResolved") == 0 && vt == DBUS_TYPE_BOOLEAN) {
            dbus_bool_t b = FALSE;
            dbus_message_iter_get_basic(&val, &b);
            resolved = (b != FALSE);
        } else if (strcmp(key, "UUIDs") == 0 && vt == DBUS_TYPE_ARRAY) {
            DBusMessageIter u;
            dbus_message_iter_recurse(&val, &u);
            while (dbus_message_iter_get_arg_type(&u) == DBUS_TYPE_STRING) {
                const char *uuid = NULL;
                dbus_message_iter_get_basic(&u, &uuid);
                if (uuid) {
                    if (ci_contains(uuid, JK_SVC_SUB))  has_bms = true;
                    if (ci_contains(uuid, NUS_SVC_SUB)) has_vesc = true;
                    if (ci_contains(uuid, PAS_SVC_SUB)) has_pas = true;
                    if (ci_contains(uuid, CSC_SVC_SUB)) has_csc = true;
                }
                dbus_message_iter_next(&u);
            }
        }
        dbus_message_iter_next(&it);
    }

    if (out_connected) *out_connected = connected;
    if (out_resolved)  *out_resolved = resolved;

    if (ci_contains(name, "JK-") || ci_contains(name, "JK_") || ci_contains(name, "JKBMS")) has_bms = true;
    if (ci_contains(name, "VESC")) has_vesc = true;
    if (ci_contains(name, "Cadence") || ci_contains(name, "BK6LS")) has_pas = true;

    (void)obj_path;
    uint8_t addr[6];
    if (!mac_to_addr(mac, addr)) return;

    pthread_mutex_lock(&s_lock);
    uint32_t mask = s_scan_mask;
    bms_scan_cb_t bms_cb = s_bms_scan_cb;
    ble_vesc_scan_cb_t vesc_cb = s_vesc_scan_cb;
    ble_cadence_scan_cb_t pas_cb = s_pas_scan_cb;
    ble_speed_scan_cb_t spd_cb = s_spd_scan_cb;
    pthread_mutex_unlock(&s_lock);

    const char *disp = name[0] ? name : mac;
    if ((mask & SCAN_BMS) && has_bms && bms_cb) {
        bms_cb(addr, addr_type, disp, (int8_t)rssi);
    }
    if ((mask & SCAN_VESC) && has_vesc && vesc_cb) {
        vesc_cb(addr, addr_type, disp, (int8_t)rssi);
    }
    if ((mask & SCAN_PAS) && has_pas && pas_cb) {
        pas_cb(addr, addr_type, disp, (int8_t)rssi);
    }
    if ((mask & SCAN_SPD) && has_csc && spd_cb) {
        spd_cb(addr, addr_type, disp, (int8_t)rssi);
    }
}

/* Walk GetManagedObjects to:
 *  - dispatch matching devices during scan
 *  - find GATT characteristics for bound BMS / VESC devices
 */
static bool scan_managed_objects(DBusConnection *conn, bool dispatch_scan,
                                 bool *bms_seen, bool *bms_conn, bool *bms_res, bool *bms_rssi,
                                 bool *vesc_seen, bool *vesc_conn, bool *vesc_res,
                                 bool *pas_seen, bool *pas_conn, bool *pas_res,
                                 bool *spd_seen, bool *spd_conn, bool *spd_res)
{
    DBusMessage *msg = dbus_message_new_method_call(
        "org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
    if (!msg) return false;
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *rep = dbus_connection_send_with_reply_and_block(conn, msg, 2500, &err);
    dbus_message_unref(msg);
    if (!rep) {
        if (dbus_error_is_set(&err)) dbus_error_free(&err);
        return false;
    }

    char bms_dev[96] = "", vesc_dev[96] = "", pas_dev[96] = "", spd_dev[96] = "";
    pthread_mutex_lock(&s_lock);
    if (s_bms.bound)  snprintf(bms_dev, sizeof bms_dev, "%s", s_bms.dev_path);
    if (s_vesc.bound) snprintf(vesc_dev, sizeof vesc_dev, "%s", s_vesc.dev_path);
    if (s_pas.bound)  snprintf(pas_dev, sizeof pas_dev, "%s", s_pas.dev_path);
    if (s_spd.bound)  snprintf(spd_dev, sizeof spd_dev, "%s", s_spd.dev_path);
    pthread_mutex_unlock(&s_lock);

    DBusMessageIter root, objs;
    if (dbus_message_iter_init(rep, &root) &&
        dbus_message_iter_get_arg_type(&root) == DBUS_TYPE_ARRAY) {
        dbus_message_iter_recurse(&root, &objs);
        while (dbus_message_iter_get_arg_type(&objs) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter oent, ifaces;
            const char *opath = NULL;
            dbus_message_iter_recurse(&objs, &oent);
            dbus_message_iter_get_basic(&oent, &opath);
            dbus_message_iter_next(&oent);
            dbus_message_iter_recurse(&oent, &ifaces);

            while (dbus_message_iter_get_arg_type(&ifaces) == DBUS_TYPE_DICT_ENTRY) {
                DBusMessageIter ient, props;
                const char *iname = NULL;
                dbus_message_iter_recurse(&ifaces, &ient);
                dbus_message_iter_get_basic(&ient, &iname);
                dbus_message_iter_next(&ient);
                dbus_message_iter_recurse(&ient, &props);

                if (strcmp(iname, "org.bluez.Device1") == 0 && opath) {
                    bool c = false, r = false, has_rssi = false;
                    if (dispatch_scan || (bms_dev[0] && strcmp(opath, bms_dev) == 0) ||
                        (vesc_dev[0] && strcmp(opath, vesc_dev) == 0) ||
                        (pas_dev[0] && strcmp(opath, pas_dev) == 0) ||
                        (spd_dev[0] && strcmp(opath, spd_dev) == 0)) {
                        inspect_device_props(opath, &props, &c, &r, &has_rssi);
                    }
                    if (bms_dev[0] && strcmp(opath, bms_dev) == 0) {
                        if (bms_seen) *bms_seen = true;
                        *bms_rssi = has_rssi;
                        if (bms_conn) *bms_conn = c;
                        if (bms_res)  *bms_res = r;
                    }
                    if (vesc_dev[0] && strcmp(opath, vesc_dev) == 0) {
                        if (vesc_seen) *vesc_seen = true;
                        if (vesc_conn) *vesc_conn = c;
                        if (vesc_res)  *vesc_res = r;
                    }
                    if (pas_dev[0] && strcmp(opath, pas_dev) == 0) {
                        if (pas_seen) *pas_seen = true;
                        if (pas_conn) *pas_conn = c;
                        if (pas_res)  *pas_res = r;
                    }
                    if (spd_dev[0] && strcmp(opath, spd_dev) == 0) {
                        if (spd_seen) *spd_seen = true;
                        if (spd_conn) *spd_conn = c;
                        if (spd_res)  *spd_res = r;
                    }
                } else if (strcmp(iname, "org.bluez.GattCharacteristic1") == 0 && opath) {
                    const char *uuid = NULL;
                    bool has_notify = false, has_write = false;
                    DBusMessageIter pit = props;
                    while (dbus_message_iter_get_arg_type(&pit) == DBUS_TYPE_DICT_ENTRY) {
                        DBusMessageIter pent, pval;
                        const char *pk = NULL;
                        dbus_message_iter_recurse(&pit, &pent);
                        dbus_message_iter_get_basic(&pent, &pk);
                        dbus_message_iter_next(&pent);
                        dbus_message_iter_recurse(&pent, &pval);
                        if (strcmp(pk, "UUID") == 0 &&
                            dbus_message_iter_get_arg_type(&pval) == DBUS_TYPE_STRING) {
                            dbus_message_iter_get_basic(&pval, &uuid);
                        } else if (strcmp(pk, "Flags") == 0 &&
                                   dbus_message_iter_get_arg_type(&pval) == DBUS_TYPE_ARRAY) {
                            DBusMessageIter fit;
                            dbus_message_iter_recurse(&pval, &fit);
                            while (dbus_message_iter_get_arg_type(&fit) == DBUS_TYPE_STRING) {
                                const char *fl = NULL;
                                dbus_message_iter_get_basic(&fit, &fl);
                                if (fl) {
                                    if (strcmp(fl, "notify") == 0 || strcmp(fl, "indicate") == 0)
                                        has_notify = true;
                                    if (strcmp(fl, "write") == 0 || strcmp(fl, "write-without-response") == 0)
                                        has_write = true;
                                }
                                dbus_message_iter_next(&fit);
                            }
                        }
                        dbus_message_iter_next(&pit);
                    }
                    if (uuid && bms_dev[0] && strncmp(opath, bms_dev, strlen(bms_dev)) == 0 &&
                        ci_contains(uuid, JK_CHR_SUB)) {
                        pthread_mutex_lock(&s_lock);
                        if (has_notify && !s_bms.tx_chr_path[0])
                            snprintf(s_bms.tx_chr_path, sizeof s_bms.tx_chr_path, "%s", opath);
                        if (has_write && !s_bms.rx_chr_path[0])
                            snprintf(s_bms.rx_chr_path, sizeof s_bms.rx_chr_path, "%s", opath);
                        pthread_mutex_unlock(&s_lock);
                    }
                    if (uuid && vesc_dev[0] && strncmp(opath, vesc_dev, strlen(vesc_dev)) == 0) {
                        pthread_mutex_lock(&s_lock);
                        if (ci_contains(uuid, NUS_RX_SUB))
                            snprintf(s_vesc.rx_chr_path, sizeof s_vesc.rx_chr_path, "%s", opath);
                        if (ci_contains(uuid, NUS_TX_SUB))
                            snprintf(s_vesc.tx_chr_path, sizeof s_vesc.tx_chr_path, "%s", opath);
                        pthread_mutex_unlock(&s_lock);
                    }
                    if (uuid && pas_dev[0] && strncmp(opath, pas_dev, strlen(pas_dev)) == 0 &&
                        ci_contains(uuid, PAS_RPM_CHR_SUB)) {
                        pthread_mutex_lock(&s_lock);
                        if (!s_pas.tx_chr_path[0])
                            snprintf(s_pas.tx_chr_path, sizeof s_pas.tx_chr_path, "%s", opath);
                        pthread_mutex_unlock(&s_lock);
                    }
                    if (uuid && spd_dev[0] && strncmp(opath, spd_dev, strlen(spd_dev)) == 0 &&
                        ci_contains(uuid, CSC_CHR_SUB)) {
                        pthread_mutex_lock(&s_lock);
                        if (!s_spd.tx_chr_path[0])
                            snprintf(s_spd.tx_chr_path, sizeof s_spd.tx_chr_path, "%s", opath);
                        pthread_mutex_unlock(&s_lock);
                    }
                }
                dbus_message_iter_next(&ifaces);
            }
            dbus_message_iter_next(&objs);
        }
    }
    dbus_message_unref(rep);
    return true;
}

static void handle_signal(DBusMessage *msg)
{
    const char *path = dbus_message_get_path(msg);
    if (!path) return;

    if (dbus_message_is_signal(msg, "org.freedesktop.DBus.Properties", "PropertiesChanged")) {
        DBusMessageIter it, dict;
        const char *iface = NULL;
        if (!dbus_message_iter_init(msg, &it) ||
            dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING) return;
        dbus_message_iter_get_basic(&it, &iface);
        if (!dbus_message_iter_next(&it) ||
            dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_ARRAY) return;
        dbus_message_iter_recurse(&it, &dict);

        if (strcmp(iface, "org.bluez.GattCharacteristic1") == 0) {
            bool is_bms_tx = false, is_vesc_tx = false, is_pas_tx = false, is_spd_tx = false;
            pthread_mutex_lock(&s_lock);
            is_bms_tx  = (s_bms.tx_chr_path[0] && strcmp(path, s_bms.tx_chr_path) == 0);
            is_vesc_tx = (s_vesc.tx_chr_path[0] && strcmp(path, s_vesc.tx_chr_path) == 0);
            is_pas_tx  = (s_pas.tx_chr_path[0] && strcmp(path, s_pas.tx_chr_path) == 0);
            is_spd_tx  = (s_spd.tx_chr_path[0] && strcmp(path, s_spd.tx_chr_path) == 0);
            pthread_mutex_unlock(&s_lock);

            if (!is_bms_tx && !is_vesc_tx && !is_pas_tx && !is_spd_tx) return;

            while (dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY) {
                DBusMessageIter ent, val;
                const char *key = NULL;
                dbus_message_iter_recurse(&dict, &ent);
                dbus_message_iter_get_basic(&ent, &key);
                dbus_message_iter_next(&ent);
                dbus_message_iter_recurse(&ent, &val);
                if (strcmp(key, "Value") == 0 &&
                    dbus_message_iter_get_arg_type(&val) == DBUS_TYPE_ARRAY) {
                    DBusMessageIter arr;
                    const uint8_t *bytes = NULL;
                    int n = 0;
                    dbus_message_iter_recurse(&val, &arr);
                    dbus_message_iter_get_fixed_array(&arr, &bytes, &n);
                    if (bytes && n > 0) {
                        if (is_bms_tx)  jk_feed_bytes(bytes, (size_t)n);
                        if (is_vesc_tx) vesc_ble_feed_bytes(bytes, (size_t)n);
                        if (is_pas_tx && n >= 2) {
                            int16_t centi = (int16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));
                            pthread_mutex_lock(&s_lock);
                            s_pas_centi_rpm = centi;
                            s_pas.last_rx_ms = rpi_tick_ms();
                            pthread_mutex_unlock(&s_lock);
                        }
                        if (is_spd_tx && n >= 7 && (bytes[0] & 0x01)) {
                            uint32_t revs = rd_u32(bytes, 1);
                            uint16_t t1024 = rd_u16(bytes, 5);
                            uint32_t now_ms = rpi_tick_ms();
                            pthread_mutex_lock(&s_lock);
                            if (s_spd_have_prev) {
                                uint32_t d_revs = revs - s_spd_prev_revs;
                                uint16_t d_t    = (uint16_t)(t1024 - s_spd_prev_t1024);
                                if (d_revs > 0 && d_revs < 10000U) {
                                    s_spd_total_revs  += d_revs;
                                    s_spd_last_d_revs  = (uint16_t)d_revs;
                                    s_spd_last_d_1024  = d_t;
                                    s_spd_rev_rx_ms    = now_ms;
                                }
                            }
                            s_spd_prev_revs  = revs;
                            s_spd_prev_t1024 = t1024;
                            s_spd_have_prev  = true;
                            s_spd.last_rx_ms = now_ms;
                            pthread_mutex_unlock(&s_lock);
                        }
                    }
                }
                dbus_message_iter_next(&dict);
            }
        }
    }
}

static void jk_send_cmd(DBusConnection *conn, const char *chr_path, uint8_t cmd)
{
    uint8_t pkt[20];
    memset(pkt, 0, sizeof pkt);
    pkt[0] = 0xAA;
    pkt[1] = 0x55;
    pkt[2] = 0x90;
    pkt[3] = 0xEB;
    pkt[4] = cmd;
    uint32_t sum = 0;
    for (int i = 0; i < 19; i++) sum += pkt[i];
    pkt[19] = (uint8_t)(sum & 0xFF);
    dbus_write_chr(conn, chr_path, pkt, sizeof pkt, false);
}

static void vesc_ble_write_framed(DBusConnection *conn, const char *chr_path,
                                  const uint8_t *frame, size_t len)
{
    /* Chunk to <=140 bytes per WriteValue so BLE MTU / RTL8733BS le_pkts never rejects large MCCONF/LISP packets */
    size_t off = 0;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > 140) chunk = 140;
        if (!dbus_write_chr(conn, chr_path, frame + off, chunk, false)) break;
        off += chunk;
    }
}

bool rpi_ble_vesc_send_payload(uint8_t target_id, const uint8_t *payload, size_t len)
{
    if (!payload || len == 0 || len + 10 > BLE_VESC_TX_MAX) return false;
    uint8_t route = settings_wrapper_get_vesc_ble_route();
    uint8_t raw[BLE_VESC_TX_MAX];
    size_t rlen = 0;
    if (route == 2 /* Forward CAN */) {
        raw[rlen++] = COMM_FORWARD_CAN;
        raw[rlen++] = target_id;
    }
    memcpy(raw + rlen, payload, len);
    rlen += len;

    pthread_mutex_lock(&s_lock);
    if (!s_vesc.connected || !s_vesc.subscribed) {
        pthread_mutex_unlock(&s_lock);
        return false;
    }
    int next = (s_ble_tx_head + 1) % BLE_VESC_TX_Q_CAP;
    if (next == s_ble_tx_tail) {
        pthread_mutex_unlock(&s_lock);
        return false;
    }
    ble_vesc_tx_item_t *it = &s_ble_tx_q[s_ble_tx_head];
    size_t pos = 0;
    if (rlen <= 255) {
        it->data[pos++] = 2;
        it->data[pos++] = (uint8_t)rlen;
    } else {
        it->data[pos++] = 3;
        it->data[pos++] = (uint8_t)(rlen >> 8);
        it->data[pos++] = (uint8_t)(rlen & 0xFF);
    }
    memcpy(it->data + pos, raw, rlen);
    pos += rlen;
    uint16_t c = crc16(raw, (unsigned)rlen);
    it->data[pos++] = (uint8_t)(c >> 8);
    it->data[pos++] = (uint8_t)(c & 0xFF);
    it->data[pos++] = 3;
    it->len = (uint16_t)pos;
    s_ble_tx_head = next;
    pthread_mutex_unlock(&s_lock);
    return true;
}

static void vesc_ble_poll_values(DBusConnection *conn, const char *chr_path)
{
    /* Poll COMM_GET_VALUES_SETUP_SELECTIVE (same mask as CAN/USB) for full telemetry + odometer */
    uint8_t payload[8];
    uint16_t plen = 0;
    uint8_t route = settings_wrapper_get_vesc_ble_route();
    if (route == 2 /* Forward CAN */) {
        payload[plen++] = COMM_FORWARD_CAN;
        payload[plen++] = settings_wrapper_get_target_vesc_id();
    }
    payload[plen++] = COMM_GET_VALUES_SETUP_SELECTIVE;
    uint32_t mask = VESC_POLL_MASK; /* unchanged telemetry fields; isolate scheduling gain */
    payload[plen++] = (uint8_t)(mask >> 24);
    payload[plen++] = (uint8_t)(mask >> 16);
    payload[plen++] = (uint8_t)(mask >> 8);
    payload[plen++] = (uint8_t)(mask & 0xFF);

    uint8_t frame[24];
    size_t pos = 0;
    frame[pos++] = 2;
    frame[pos++] = (uint8_t)plen;
    memcpy(frame + pos, payload, plen);
    pos += plen;
    uint16_t c = crc16(payload, plen);
    frame[pos++] = (uint8_t)(c >> 8);
    frame[pos++] = (uint8_t)(c & 0xFF);
    frame[pos++] = 3;

    pthread_mutex_lock(&s_lock);
    vesc_poll_start(&s_vesc.poll, rpi_tick_ms(), mask);
    pthread_mutex_unlock(&s_lock);
    bool sent = dbus_write_chr(conn, chr_path, frame, pos, false);
    pthread_mutex_lock(&s_lock);
    if (sent) s_vesc.requests++;
    else vesc_poll_send_failed(&s_vesc.poll, rpi_tick_ms());
    pthread_mutex_unlock(&s_lock);
}

/* Only the central worker owns this slot. Dispatch signals through a filter
 * so libdbus can route method replies to their pending calls. */
static struct {
    DBusPendingCall *call;
    ble_peer_t *peer;
    const char *tag;
    char path[96];
    uint32_t started, replies;
    bool cancelling;
} pending;

static DBusHandlerResult central_filter(DBusConnection *conn, DBusMessage *msg, void *data)
{
    (void)conn;
    (void)data;
    if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_SIGNAL) handle_signal(msg);
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static bool queue_device_call(DBusConnection *conn, const char *method, int timeout)
{
    DBusMessage *msg = dbus_message_new_method_call("org.bluez", pending.path,
                                                    "org.bluez.Device1", method);
    if (!msg) return false;
    bool ok = dbus_connection_send_with_reply(conn, msg, &pending.call, timeout);
    dbus_message_unref(msg);
    return ok && pending.call;
}

static bool begin_connect(DBusConnection *conn, ble_peer_t *peer, const char *tag, const char *path)
{
    if (pending.call) return false;
    pending.peer = peer;
    pending.tag = tag;
    pending.started = rpi_tick_ms();
    pending.cancelling = false;
    snprintf(pending.path, sizeof pending.path, "%s", path);
    pthread_mutex_lock(&s_lock);
    pending.replies = s_bms.replies;
    pthread_mutex_unlock(&s_lock);
    return queue_device_call(conn, "Connect", peer == &s_bms ? 9000 : 6000);
}

/* Check against a fresh snapshot before cancelling a timed-out request.
 * Never disconnect a link which already came up during service discovery. */
static void finish_connect(DBusConnection *conn, bool connected)
{
    if (!pending.call || !dbus_pending_call_get_completed(pending.call)) return;
    DBusMessage *reply = dbus_pending_call_steal_reply(pending.call);
    dbus_pending_call_unref(pending.call);
    pending.call = NULL;
    const char *error = reply ? dbus_message_get_error_name(reply) : DBUS_ERROR_NO_REPLY;
    bool timeout = error && !strcmp(error, DBUS_ERROR_NO_REPLY);
    pthread_mutex_lock(&s_lock);
    ble_peer_t *p = pending.peer;
    bool current = p->bound && !strcmp(p->dev_path, pending.path);
    if (current && !pending.cancelling) {
        if (connected || !error) p->fail_streak = 0;
        else if (timeout) p->fail_streak = 2;
    }
    unsigned frames = s_bms.replies - pending.replies;
    pthread_mutex_unlock(&s_lock);
    fprintf(stderr, "rpi_ble_central: %s %s %s after %ums, BMS frames=%u\n",
            pending.tag, pending.cancelling ? "Disconnect" : "Connect",
            error ? error : "OK", (unsigned)(rpi_tick_ms() - pending.started), frames);
    if (reply) dbus_message_unref(reply);
    if (current && timeout && !connected && !pending.cancelling) {
        pending.cancelling = true;
        queue_device_call(conn, "Disconnect", 1500);
    }
}

/* TF811: tune only the outgoing VESC link, never other BLE sensors or
 * the phone GATT connection. Confirm the actual interval before increasing
 * read traffic. The monitor socket is temporary and nonblocking. */
#ifdef TF811_PORT
static int s_vesc_interval_mon = -1;
static int s_vesc_interval_handle = -1;
static uint32_t s_vesc_interval_started;
static bool s_vesc_interval_fast;
static unsigned le16u(const uint8_t *p) { return p[0] | ((unsigned)p[1] << 8); }
static void vesc_interval_reset(void)
{
    if (s_vesc_interval_mon >= 0) close(s_vesc_interval_mon);
    s_vesc_interval_mon = -1;
    s_vesc_interval_handle = -1;
    s_vesc_interval_fast = false;
}
static void vesc_interval_request(const uint8_t addr[6])
{
    vesc_interval_reset();
    int fd = socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI);
    if (fd < 0) return;
    struct hci_conn_list_req *req = calloc(1, sizeof(*req) + 32 * sizeof(struct hci_conn_info));
    if (!req) { close(fd); return; }
    req->dev_id = 0;
    req->conn_num = 32;
    int handle = -1;
    if (ioctl(fd, HCIGETCONNLIST, req) == 0) {
        for (unsigned i = 0; i < req->conn_num; i++)
            if (req->conn_info[i].out && req->conn_info[i].type == 0x80 &&
                !memcmp(req->conn_info[i].bdaddr.b, addr, 6)) {
                handle = req->conn_info[i].handle;
                break;
            }
    }
    free(req);
    if (handle < 0) { close(fd); return; }
    int mon = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_NONBLOCK, BTPROTO_HCI);
    struct sockaddr_hci ma = {.hci_family=AF_BLUETOOTH, .hci_dev=HCI_DEV_NONE, .hci_channel=HCI_CHANNEL_MONITOR};
    struct sockaddr_hci ra = {.hci_family=AF_BLUETOOTH, .hci_dev=0, .hci_channel=HCI_CHANNEL_RAW};
    if (mon < 0 || bind(mon,(void*)&ma,sizeof(ma)) < 0 || bind(fd,(void*)&ra,sizeof(ra)) < 0) {
        if (mon >= 0) close(mon);
        close(fd);
        return;
    }
    /* LE Connection Update: 15..20 ms, latency=0, supervision=4000ms.
     * Command targets the verified active VESC connection handle. */
    uint8_t cmd[] = {1,0x13,0x20,14, handle&255,handle>>8,12,0,16,0,0,0,0x90,1,0,0,0,0};
    ssize_t sent = send(fd,cmd,sizeof(cmd),0);
    close(fd);
    if (sent != (ssize_t)sizeof(cmd)) { close(mon); return; }
    s_vesc_interval_mon = mon;
    s_vesc_interval_handle = handle;
    s_vesc_interval_started = rpi_tick_ms();
    fprintf(stderr,"rpi_ble_central: VESC interval request 15-20ms (handle=%d)\n",handle);
}
static void vesc_interval_check(uint32_t now)
{
    if (s_vesc_interval_mon < 0) return;
    uint8_t b[2048];
    for (int i=0;i<64;i++) {
        ssize_t n=recv(s_vesc_interval_mon,b,sizeof(b),MSG_DONTWAIT);
        if(n<0)break;
        if(n<18 || le16u(b)!=3 || le16u(b+2)!=0)continue;
        uint8_t *e=b+6;
        if(e[0]==0x3e && e[2]==3 && le16u(e+4)==(unsigned)s_vesc_interval_handle) {
            unsigned units=le16u(e+6);
            bool ok=e[3]==0 && units>=6 && units<=16 && le16u(e+8)==0;
            fprintf(stderr,"rpi_ble_central: VESC interval event status=%u interval=%u.%02u ms latency=%u\n",
                    e[3], units*5/4, (units*25)%100, le16u(e+8));
            close(s_vesc_interval_mon); s_vesc_interval_mon=-1;
            s_vesc_interval_fast=ok;
            return;
        }
    }
    if(now - s_vesc_interval_started >= 2000U) {
        fprintf(stderr,"rpi_ble_central: VESC interval not confirmed; keeping normal read rate\n");
        vesc_interval_reset();
    }
}
#else
#define vesc_interval_reset() ((void)0)
#define vesc_interval_check(now) ((void)(now))
#endif

static bool service_peer(DBusConnection *conn, ble_peer_t *p, const char *tag,
                         bool is_seen, bool is_connected, bool is_resolved, uint32_t now,
                         bool is_bms, bool allow_connect)
{
    char dev[96], rx[128], tx[128];
    bool bound, need_disc, sub;
    uint32_t last_try, last_poll;

    pthread_mutex_lock(&s_lock);
    bound = p->bound;
    need_disc = p->need_disconnect;
    p->need_disconnect = false;
    sub = p->subscribed;
    last_try = p->last_try_ms;
    last_poll = p->last_poll_ms;
    snprintf(dev, sizeof dev, "%s", p->dev_path);
    snprintf(rx, sizeof rx, "%s", p->rx_chr_path);
    snprintf(tx, sizeof tx, "%s", p->tx_chr_path);
    if (!is_connected && p->connected) {
        p->connected = false;
        p->subscribed = false;
        p->rx_chr_path[0] = '\0';
        p->tx_chr_path[0] = '\0';
        p->devinfo_sent = false;
        p->last_try_ms = 0; /* retry promptly after an unexpected drop */
        p->fail_streak = 0;
        p->reconnects++;
        if (p == &s_vesc) { vesc_interval_reset(); memset(&p->poll, 0, sizeof p->poll); }
    } else {
        p->connected = is_connected;
    }
    pthread_mutex_unlock(&s_lock);

    if (need_disc && dev[0]) {
        dbus_call_simple(conn, dev, "org.bluez.Device1", "Disconnect", 1500);
        return false;
    }
    if (!bound || !dev[0]) return false;

    if (!is_connected) {
        /* If BlueZ does not have the Device1 object in cache yet (e.g. after reboot
         * or cache expiry), wait for the background auto-scan to rediscover it. */
        if (!is_seen || !allow_connect) return false;

        uint8_t streak;
        pthread_mutex_lock(&s_lock);
        streak = p->fail_streak;
        pthread_mutex_unlock(&s_lock);
        uint32_t backoff = 2000U;
        if (streak == 1) backoff = 4000U;
        else if (streak == 2) backoff = 10000U;
        else if (streak >= 3) backoff = 20000U;
        if (last_try == 0 || (now - last_try >= backoff)) {
            pthread_mutex_lock(&s_lock);
            p->last_try_ms = now ? now : 1;
            if (p->fail_streak < 10) p->fail_streak++;
            pthread_mutex_unlock(&s_lock);
            fprintf(stderr, "rpi_ble_central: connecting %s (%s) [next retry %us]...\n",
                    tag, dev, (unsigned)(backoff / 1000U));
            return begin_connect(conn, p, tag, dev);
        }
        return false;
    } else {
        pthread_mutex_lock(&s_lock);
        p->fail_streak = 0;
        pthread_mutex_unlock(&s_lock);
    }

    if (is_resolved && !sub && tx[0]) {
        char serr[160];
        bool ok = dbus_call_simple_err(conn, tx, "org.bluez.GattCharacteristic1", "StartNotify", 2000, serr, sizeof serr);
        if (!ok && serr[0] && ci_contains(serr, "already")) {
            ok = true;
        }
        if (ok) {
            fprintf(stderr, "rpi_ble_central: %s subscribed (%s)\n", tag, tx);
            pthread_mutex_lock(&s_lock);
            p->subscribed = true;
            p->devinfo_sent = false;
            if (p == &s_vesc) memset(&p->poll, 0, sizeof p->poll);
            pthread_mutex_unlock(&s_lock);
            sub = true;
#ifdef TF811_PORT
            if (p == &s_vesc && settings_wrapper_get_vesc_link_ble()) {
                uint8_t addr[6];
                pthread_mutex_lock(&s_lock);
                memcpy(addr, p->addr, sizeof(addr));
                pthread_mutex_unlock(&s_lock);
                vesc_interval_request(addr);
            }
#endif
        } else if (serr[0]) {
            fprintf(stderr, "rpi_ble_central: %s StartNotify failed: %s\n", tag, serr);
        }
    }

    if (sub && rx[0]) {
        if (!is_bms) {
            /* Drain queued VESC BLE packets (Config / LISP / IO / PAS) first */
            for (;;) {
                ble_vesc_tx_item_t item;
                bool has = false;
                pthread_mutex_lock(&s_lock);
                if (s_ble_tx_tail != s_ble_tx_head) {
                    item = s_ble_tx_q[s_ble_tx_tail];
                    s_ble_tx_tail = (s_ble_tx_tail + 1) % BLE_VESC_TX_Q_CAP;
                    has = true;
                }
                pthread_mutex_unlock(&s_lock);
                if (!has) break;
                vesc_ble_write_framed(conn, rx, item.data, item.len);
            }
        }
        if (is_bms && now - last_poll >= 1000U && !vct_busy() && !vesc_lisp_code_busy()) {
            pthread_mutex_lock(&s_lock);
            p->last_poll_ms = now;
            bool need_info = !p->devinfo_sent;
            if (need_info) p->devinfo_sent = true;
            pthread_mutex_unlock(&s_lock);
            if (need_info) jk_send_cmd(conn, rx, 0x97);
            jk_send_cmd(conn, rx, 0x96);
        } else if (p == &s_vesc) {
            if (!vct_busy() && !vesc_lisp_code_busy()) {
                pthread_mutex_lock(&s_lock);
                bool ready = vesc_poll_ready(&p->poll, rpi_tick_ms());
                pthread_mutex_unlock(&s_lock);
                if (ready) vesc_ble_poll_values(conn, rx);
            }
        }
    }
    return false;
}

static void *central_thread(void *arg)
{
    (void)arg;
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *conn = dbus_bus_get_private(DBUS_BUS_SYSTEM, &err);
    if (!conn || dbus_error_is_set(&err)) {
        fprintf(stderr, "rpi_ble_central: D-Bus connect failed: %s\n",
                dbus_error_is_set(&err) ? err.message : "unknown");
        if (dbus_error_is_set(&err)) dbus_error_free(&err);
        return NULL;
    }

    if (!dbus_connection_add_filter(conn, central_filter, NULL, NULL)) {
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        return NULL;
    }
    dbus_bus_add_match(conn,
        "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged'",
        &err);
    if (dbus_error_is_set(&err)) dbus_error_free(&err);
    dbus_connection_flush(conn);

    fprintf(stderr, "rpi_ble_central: BlueZ BLE Central worker started\n");

    uint32_t last_obj_poll_ms = 0;
    uint32_t last_vlp_poll_ms = 0;
    uint32_t last_poll_report_ms = 0, last_poll_completed = 0;
    uint32_t auto_scan_until_ms = 0;
    uint32_t last_auto_scan_ms = 0;
    uint32_t scan_frames = 0;
    uint8_t  auto_scan_misses  = 0;
    const uint32_t wait_start = rpi_tick_ms();
    while (s_running && !rpi_ble_powered(conn)) usleep(100000);
    const uint32_t worker_start_ms = rpi_tick_ms();
    fprintf(stderr, "rpi_ble_central: adapter powered after %ums wait\n",
            (unsigned)(worker_start_ms - wait_start));
    bool jk_detected = false;
    bool startup_complete = false;

    while (s_running) {
        pthread_mutex_lock(&s_lock);
        bool fast_dispatch = !pal_has_wired_vesc() && s_vesc.connected && s_vesc.subscribed;
        pthread_mutex_unlock(&s_lock);
        if (!dbus_connection_read_write_dispatch(conn, fast_dispatch ? 10 : 40)) break;
        for (int n = 0; n < 64 && dbus_connection_get_dispatch_status(conn) == DBUS_DISPATCH_DATA_REMAINS; n++)
            dbus_connection_dispatch(conn);

        uint32_t now = rpi_tick_ms();
        vesc_interval_check(now);
        if (now - last_poll_report_ms >= 5000U) {
            uint32_t span = now - last_poll_report_ms;
            pthread_mutex_lock(&s_lock);
            vesc_poll_t report = s_vesc.poll;
            bool report_connected = s_vesc.connected && s_vesc.subscribed;
            pthread_mutex_unlock(&s_lock);
            if (report_connected && report.completed && report.completed >= last_poll_completed)
                fprintf(stderr, "rpi_ble_poll: %.1f Hz, mean RTT %.1f ms, max %u ms, timeouts %u, write failures %u\n",
                    (double)(report.completed-last_poll_completed)*1000.0/span,
                    (double)report.rtt_total_ms/report.completed, report.rtt_max_ms,
                    report.timeouts, report.write_failures);
            last_poll_completed = report.completed;
            last_poll_report_ms = now;
        }

        pthread_mutex_lock(&s_lock);
        if (s_scan_mask != 0 && now >= s_scan_deadline_ms) {
            s_scan_mask = 0;
        }
        bool user_disc = (s_scan_mask != 0);
        bool vlp_ready = s_vesc.connected && s_vesc.subscribed;
        pthread_mutex_unlock(&s_lock);

        /* Preserve the normal LISP drawer and Realtime IO (ADC/PPM) polling
         * cadence when VESC runs over BLE (both TF811 and RPi BLE mode, where
         * CAN polling is disabled). Pause while config or LISP code transfer
         * is active so 134B dash replies do not collide with config/LISP RX. */
        if (vlp_ready &&
            settings_wrapper_get_vesc_link_ble() &&
            !vct_busy() && !vesc_lisp_code_busy() &&
            now - last_vlp_poll_ms >= 220U) {
            last_vlp_poll_ms = now;
            vesc_lisp_panel_dash_loop();
            vesc_lisp_panel_poll_loop();
            if (vesc_io_data_is_active()) {
                vesc_io_data_loop();
            }
        }

        bool auto_disc = (!user_disc && auto_scan_until_ms != 0 && now < auto_scan_until_ms);
            bool auto_scan_just_ended = false;
            if (auto_scan_until_ms != 0 && now >= auto_scan_until_ms) {
                auto_scan_until_ms = 0;
                auto_scan_just_ended = true;
            }
            bool want_disc = user_disc || auto_disc;

            if (auto_scan_just_ended) {
                /* Reset fail_streak/backoff on any bound peer that was seen during the scan
                 * so we immediately attempt a fresh Connect now that discovery has stopped. */
                pthread_mutex_lock(&s_lock);
                ble_peer_t *peers[4] = { &s_bms, &s_vesc, &s_pas, &s_spd };
                for (int pi = 0; pi < 4; pi++) {
                    if (peers[pi]->bound && !peers[pi]->connected && peers[pi]->fail_streak >= 2) {
                        peers[pi]->fail_streak = 0;
                        peers[pi]->last_try_ms = 0;
                    }
                }
                pthread_mutex_unlock(&s_lock);
            }

        if (want_disc && !s_discovery_active) {
            set_le_discovery_filter(conn);
            if (dbus_call_simple(conn, ADAPTER_PATH, "org.bluez.Adapter1", "StartDiscovery", 2000)) {
                s_discovery_active = true;
                scan_frames = s_bms.replies;
                fprintf(stderr, "rpi_ble_central: LE discovery started (%s)\n",
                        user_disc ? "user" : "auto-reconnect");
            }
        } else if (!want_disc && s_discovery_active) {
            dbus_call_simple(conn, ADAPTER_PATH, "org.bluez.Adapter1", "StopDiscovery", 1500);
            s_discovery_active = false;
            fprintf(stderr, "rpi_ble_central: LE discovery stopped, BMS frames=%u\n", (unsigned)(s_bms.replies - scan_frames));
        }

        uint32_t poll_interval = (want_disc || pending.call || !startup_complete) ? 300U : 1000U;
        if (last_obj_poll_ms == 0 || (now - last_obj_poll_ms >= poll_interval)) {
            last_obj_poll_ms = now ? now : 1;
            bool bms_s = false, bms_c = false, bms_r = false, bms_rssi = false;
            bool vesc_s = false, vesc_c = false, vesc_r = false;
            bool pas_s = false, pas_c = false, pas_r = false;
            bool spd_s = false, spd_c = false, spd_r = false;
            if (!scan_managed_objects(conn, user_disc,
                                 &bms_s, &bms_c, &bms_r, &bms_rssi,
                                 &vesc_s, &vesc_c, &vesc_r,
                                 &pas_s, &pas_c, &pas_r,
                                 &spd_s, &spd_c, &spd_r)) continue;
            if (pending.call) {
                bool connected = pending.peer == &s_bms ? bms_c : pending.peer == &s_vesc ? vesc_c :
                                 pending.peer == &s_pas ? pas_c : spd_c;
                finish_connect(conn, connected);
            }

            /* A cached Device1 alone says nothing about radio reachability.
             * Latch RSSI before StopDiscovery clears it. Allow a fallback
             * for adapters which never report RSSI. */
            if (!jk_detected && (bms_c || (s_discovery_active && bms_rssi))) {
                jk_detected = true;
                fprintf(stderr, "rpi_ble_central: JK-BMS detected after %ums\n",
                        (unsigned)(now - worker_start_ms));
            }
            if (!startup_complete && !user_disc && !jk_detected &&
                now - worker_start_ms < 4000U) bms_s = false;
            pthread_mutex_lock(&s_lock);
            bool need_bms_scan  = s_bms.bound  && !bms_c  && (!bms_s  || s_bms.fail_streak  >= 2);
            bool need_vesc_scan = s_vesc.bound && !vesc_c && (!vesc_s || s_vesc.fail_streak >= 2);
            bool need_pas_scan  = s_pas.bound  && !pas_c  && (!pas_s  || s_pas.fail_streak  >= 2);
            bool need_spd_scan  = s_spd.bound  && !spd_c  && (!spd_s  || s_spd.fail_streak  >= 2);
            /* Only treat a peer as "ready now" if it is seen, healthy, AND its retry backoff has
             * expired — otherwise a sleeping cached peer (e.g. PAS) would permanently block
             * auto-scan for another peer (e.g. JK-BMS) that needs rediscovery. */
            bool bms_ready_now  = s_bms.bound  && !bms_c  && bms_s  && s_bms.fail_streak  < 2 &&
                                  (s_bms.last_try_ms  == 0 || (now - s_bms.last_try_ms)  >= (s_bms.fail_streak  ? 4000U : 2000U));
            bool vesc_ready_now = s_vesc.bound && !vesc_c && vesc_s && s_vesc.fail_streak < 2 &&
                                  (s_vesc.last_try_ms == 0 || (now - s_vesc.last_try_ms) >= (s_vesc.fail_streak ? 4000U : 2000U));
            bool pas_ready_now  = s_pas.bound  && !pas_c  && pas_s  && s_pas.fail_streak  < 2 &&
                                  (s_pas.last_try_ms  == 0 || (now - s_pas.last_try_ms)  >= (s_pas.fail_streak  ? 4000U : 2000U));
            bool spd_ready_now  = s_spd.bound  && !spd_c  && spd_s  && s_spd.fail_streak  < 2 &&
                                  (s_spd.last_try_ms  == 0 || (now - s_spd.last_try_ms)  >= (s_spd.fail_streak  ? 4000U : 2000U));
            /* Give JK a bounded head start. A cached PAS can otherwise occupy
             * the controller while BlueZ is still establishing the BMS link. */
            /* PAS Connect blocks dispatch, so wait for telemetry, not just Notify. */
            if (!startup_complete && (!s_bms.bound || s_bms_telem.has_data ||
                                      user_disc || now - worker_start_ms >= 12000U)) {
                startup_complete = true;
                struct timespec boot = {0};
                clock_gettime(CLOCK_MONOTONIC, &boot);
                fprintf(stderr, "rpi_ble_central: BMS priority ended after %ums (subscribed=%d data=%d uptime=%ld.%03lds)\n",
                        (unsigned)(now - worker_start_ms), (int)s_bms.subscribed,
                        (int)s_bms_telem.has_data, (long)boot.tv_sec, boot.tv_nsec / 1000000L);
            }
            bool any_ready = bms_ready_now ||
                             (startup_complete && (vesc_ready_now || pas_ready_now || spd_ready_now));
            pthread_mutex_unlock(&s_lock);

            bool need_any_scan = need_bms_scan ||
                                 (startup_complete && (need_vesc_scan || need_pas_scan || need_spd_scan));
            if (auto_disc && (any_ready || !need_any_scan)) {
                /* Stop auto-scan the instant ANY bound device appears (e.g. JK-BMS) so a
                 * sleeping PAS/speed sensor never delays connecting to the battery! */
                auto_scan_until_ms = 0;
                auto_scan_misses = 0;
                if (s_discovery_active) {
                    dbus_call_simple(conn, ADAPTER_PATH, "org.bluez.Adapter1", "StopDiscovery", 1500);
                    s_discovery_active = false;
                    fprintf(stderr, "rpi_ble_central: bound device ready, stopping auto-scan\n");
                }
                want_disc = false;
            } else if (!want_disc && !pending.call && !any_ready && need_any_scan) {
                /* Short 2.5s auto-scan with 5s -> 10s -> 15s gap so sleeping PAS/BMS
                 * reconnect quickly (~5-15s) while leaving ~85% airtime for BLE advertising. */
                uint32_t gap = 5000U;
                if (auto_scan_misses == 1) gap = 10000U;
                else if (auto_scan_misses >= 2) gap = 15000U;
                /* A sleeping PAS may wake on any pedal stroke. Keep the
                 * normal cadence without extending the 2.5 s scan window. */
                if (need_pas_scan) gap = 5000U;
                if (!startup_complete) gap = 3000U;
                if (last_auto_scan_ms == 0 || (now - last_auto_scan_ms) >= gap) {
                    last_auto_scan_ms = now ? now : 1;
                    auto_scan_until_ms = now + 2500U;
                    if (auto_scan_misses < 5) auto_scan_misses++;
                }
            }

            {
                /* Discovery only gates NEW connections, never existing links. */
                bool can_conn = !want_disc && !pending.call && !auto_scan_until_ms;
                if (service_peer(conn, &s_bms,  "JK-BMS", bms_s,  bms_c,  bms_r,  now, true,  can_conn)) can_conn = false;
                if (!startup_complete) can_conn = false;
                if (service_peer(conn, &s_vesc, "VESC",   vesc_s, vesc_c, vesc_r, now, false, can_conn)) can_conn = false;
                if (service_peer(conn, &s_pas,  "PAS",    pas_s,  pas_c,  pas_r,  now, false, can_conn)) can_conn = false;
                if (service_peer(conn, &s_spd,  "SPEED",  spd_s,  spd_c,  spd_r,  now, false, can_conn)) can_conn = false;
            }
        } else {
            /* Response-driven VESC BLE polling when connected & subscribed */
            pthread_mutex_lock(&s_lock);
            bool poll_vesc = s_vesc.connected && s_vesc.subscribed;
            bool poll_bms = s_bms.connected && s_bms.subscribed;
            pthread_mutex_unlock(&s_lock);
            if (poll_bms) service_peer(conn, &s_bms, "JK-BMS", true, true, true, now, true, false);
            if (poll_vesc) {
                service_peer(conn, &s_vesc, "VESC", true, true, true, now, false, false);
            }
        }
    }

    vesc_interval_reset();
    if (pending.call) {
        dbus_pending_call_cancel(pending.call);
        dbus_pending_call_unref(pending.call);
        pending.call = NULL;
    }
    if (s_discovery_active) {
        dbus_call_simple(conn, ADAPTER_PATH, "org.bluez.Adapter1", "StopDiscovery", 1000);
    }
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    return NULL;
}
#endif /* !RPI_UNIT_TEST */

void rpi_ble_central_start(void)
{
    if (s_running) return;
    pthread_mutex_lock(&s_lock);
    memset(&s_bms, 0, sizeof s_bms);
    memset(&s_vesc, 0, sizeof s_vesc);
    memset(&s_pas, 0, sizeof s_pas);
    memset(&s_spd, 0, sizeof s_spd);
    s_pas_centi_rpm = 0;
    s_spd_have_prev = false;
    s_spd_total_revs = 0;
    s_spd_last_d_revs = 0;
    s_spd_last_d_1024 = 0;
    s_spd_rev_rx_ms = 0;
    memset(&s_bms_telem, 0, sizeof s_bms_telem);
    s_bms_telem.soc = NAN;
    s_bms_telem.remaining_ah = NAN;
    s_bms_telem.full_ah = NAN;
    s_bms_telem.temp1 = s_bms_telem.temp2 = s_bms_telem.temp_mos = NAN;
    s_bms_telem.soh = NAN;
    load_bindings_locked();
    pthread_mutex_unlock(&s_lock);

    s_running = true;
#ifndef RPI_UNIT_TEST
    if (pthread_create(&s_tid, NULL, central_thread, NULL) == 0) {
        s_started = true;
    }
#endif
}

void rpi_ble_central_stop(void)
{
    if (!s_running) return;
    s_running = false;
    if (s_started) {
        pthread_join(s_tid, NULL);
        s_started = false;
    }
}

/* ---------------- Public API: JK-BMS (bms_battery_*) ---------------- */

void bms_battery_init(void) { }

void bms_battery_scan_start(void)
{
    pthread_mutex_lock(&s_lock);
    s_scan_mask |= SCAN_BMS;
    s_scan_deadline_ms = rpi_tick_ms() + 12000U;
    pthread_mutex_unlock(&s_lock);
}

void bms_battery_scan_stop(void)
{
    pthread_mutex_lock(&s_lock);
    s_scan_mask &= ~SCAN_BMS;
    pthread_mutex_unlock(&s_lock);
}

void bms_battery_set_scan_cb(bms_scan_cb_t cb)
{
    pthread_mutex_lock(&s_lock);
    s_bms_scan_cb = cb;
    pthread_mutex_unlock(&s_lock);
}

void bms_battery_select(const uint8_t addr[6], uint8_t addr_type)
{
    pthread_mutex_lock(&s_lock);
    s_scan_mask &= ~SCAN_BMS;
    memcpy(s_bms.addr, addr, 6);
    s_bms.addr_type = addr_type;
    s_bms.bound = true;
    s_bms.connected = false;
    s_bms.subscribed = false;
    s_bms.rx_chr_path[0] = '\0';
    s_bms.tx_chr_path[0] = '\0';
    s_bms.last_try_ms = 0;
    s_bms.fail_streak = 0;
    addr_to_mac(addr, s_bms.mac_str);
    mac_to_dev_path(s_bms.mac_str, s_bms.dev_path);
    save_bindings_locked();
    pthread_mutex_unlock(&s_lock);
    fprintf(stderr, "rpi_ble_central: bound JK-BMS %s\n", s_bms.mac_str);
}

void bms_battery_forget(void)
{
    pthread_mutex_lock(&s_lock);
    s_bms.bound = false;
    s_bms.need_disconnect = true;
    s_bms.connected = false;
    s_bms.subscribed = false;
    s_bms_telem.has_data = false;
    s_bms_telem.connected = false;
    save_bindings_locked();
    pthread_mutex_unlock(&s_lock);
}

bool bms_battery_is_bound(void)
{
    pthread_mutex_lock(&s_lock);
    bool b = s_bms.bound;
    pthread_mutex_unlock(&s_lock);
    return b;
}

void bms_battery_get(bms_telem_t *out)
{
    if (!out) return;
    uint32_t now = rpi_tick_ms();
    pthread_mutex_lock(&s_lock);
    *out = s_bms_telem;
    out->bound = s_bms.bound;
    out->subscribed = s_bms.subscribed;
    out->scanning = (s_scan_mask & SCAN_BMS) != 0;
    out->age_ms = s_bms_telem.has_data ? (now - s_bms.last_rx_ms) : UINT32_MAX;
    out->fresh = s_bms_telem.has_data && (out->age_ms < 10000U);
    out->connected = s_bms.connected && s_bms_telem.has_data;
    pthread_mutex_unlock(&s_lock);
}

/* ---------------- Public API: VESC BLE (ble_vesc_* / vesc_ble_link_*) ---------------- */

void ble_vesc_set_scan_cb(ble_vesc_scan_cb_t cb)
{
    pthread_mutex_lock(&s_lock);
    s_vesc_scan_cb = cb;
    pthread_mutex_unlock(&s_lock);
}

void ble_vesc_scan_start(void)
{
    pthread_mutex_lock(&s_lock);
    s_scan_mask |= SCAN_VESC;
    s_scan_deadline_ms = rpi_tick_ms() + 12000U;
    pthread_mutex_unlock(&s_lock);
}

void ble_vesc_scan_stop(void)
{
    pthread_mutex_lock(&s_lock);
    s_scan_mask &= ~SCAN_VESC;
    pthread_mutex_unlock(&s_lock);
}

void vesc_ble_link_select(const uint8_t addr[6], uint8_t addr_type)
{
    pthread_mutex_lock(&s_lock);
    s_scan_mask &= ~SCAN_VESC;
    memcpy(s_vesc.addr, addr, 6);
    s_vesc.addr_type = addr_type;
    s_vesc.bound = true;
    s_vesc.connected = false;
    s_vesc.subscribed = false;
    s_vesc.rx_chr_path[0] = '\0';
    s_vesc.tx_chr_path[0] = '\0';
    s_vesc.last_try_ms = 0;
    addr_to_mac(addr, s_vesc.mac_str);
    mac_to_dev_path(s_vesc.mac_str, s_vesc.dev_path);
    save_bindings_locked();
    pthread_mutex_unlock(&s_lock);
    fprintf(stderr, "rpi_ble_central: bound VESC BLE %s\n", s_vesc.mac_str);
}

void vesc_ble_link_forget(void)
{
    pthread_mutex_lock(&s_lock);
    s_vesc.bound = false;
    s_vesc.need_disconnect = true;
    s_vesc.connected = false;
    s_vesc.subscribed = false;
    save_bindings_locked();
    pthread_mutex_unlock(&s_lock);
}

void vesc_ble_link_get_telem(vesc_ble_telem_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    pthread_mutex_lock(&s_lock);
    out->bound = s_vesc.bound;
    out->connected = s_vesc.connected;
    out->ready = s_vesc.connected && s_vesc.subscribed;
    out->scanning = (s_scan_mask & SCAN_VESC) != 0;
    out->mtu = out->connected ? 247 : 0;
    out->reconnects = s_vesc.reconnects;
    out->requests = s_vesc.requests;
    out->replies = s_vesc.replies;
    out->peer = (s_vesc.replies > 0) ? VESC_BLE_PEER_CONTROLLER : VESC_BLE_PEER_UNKNOWN;
    out->peer_id = settings_wrapper_get_target_vesc_id();
    out->wrapping = (settings_wrapper_get_vesc_ble_route() == 2);
    pthread_mutex_unlock(&s_lock);
}

/* ---------------- Public API: PAS Cadence & Wheel Speed discovery ---------------- */

void ble_cadence_client_init(void) { }
void ble_cadence_on_ble_sync(uint8_t t) { (void)t; }
void ble_cadence_set_scan_cb(ble_cadence_scan_cb_t cb)
{
    pthread_mutex_lock(&s_lock);
    s_pas_scan_cb = cb;
    pthread_mutex_unlock(&s_lock);
}
void ble_cadence_scan_start(void)
{
    pthread_mutex_lock(&s_lock);
    s_scan_mask |= SCAN_PAS;
    s_scan_deadline_ms = rpi_tick_ms() + 12000U;
    pthread_mutex_unlock(&s_lock);
}
void ble_cadence_scan_stop(void)
{
    pthread_mutex_lock(&s_lock);
    s_scan_mask &= ~SCAN_PAS;
    pthread_mutex_unlock(&s_lock);
}
void ble_cadence_bind(const uint8_t a[6], uint8_t t)
{
    pthread_mutex_lock(&s_lock);
    memset(&s_pas, 0, sizeof s_pas);
    memcpy(s_pas.addr, a, 6);
    s_pas.addr_type = t;
    s_pas.bound = true;
    addr_to_mac(a, s_pas.mac_str);
    mac_to_dev_path(s_pas.mac_str, s_pas.dev_path);
    s_pas_centi_rpm = 0;
    s_scan_mask &= ~SCAN_PAS;
    save_bindings_locked();
    fprintf(stderr, "rpi_ble_central: bound PAS -> %s\n", s_pas.mac_str);
    pthread_mutex_unlock(&s_lock);
}
void ble_cadence_forget(void)
{
    pthread_mutex_lock(&s_lock);
    s_pas.bound = false;
    s_pas.need_disconnect = s_pas.connected;
    s_pas.connected = false;
    s_pas.subscribed = false;
    s_pas.tx_chr_path[0] = '\0';
    s_pas_centi_rpm = 0;
    save_bindings_locked();
    fprintf(stderr, "rpi_ble_central: forgot PAS\n");
    pthread_mutex_unlock(&s_lock);
}
bool ble_cadence_is_bound(void)
{
    pthread_mutex_lock(&s_lock);
    bool b = s_pas.bound;
    pthread_mutex_unlock(&s_lock);
    return b;
}
void ble_cadence_get(ble_cadence_state_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    uint32_t now = rpi_tick_ms();
    pthread_mutex_lock(&s_lock);
    out->scanning  = (s_scan_mask & SCAN_PAS) != 0;
    out->bound     = s_pas.bound;
    out->connected = s_pas.connected && s_pas.subscribed;
    out->centi_rpm = s_pas_centi_rpm;
    out->age_ms    = s_pas.last_rx_ms ? (now - s_pas.last_rx_ms) : UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
    out->battery = 0xFF;
}

void ble_speed_client_init(void) { }
void ble_speed_on_ble_sync(uint8_t t) { (void)t; }
void ble_speed_set_scan_cb(ble_speed_scan_cb_t cb)
{
    pthread_mutex_lock(&s_lock);
    s_spd_scan_cb = cb;
    pthread_mutex_unlock(&s_lock);
}
void ble_speed_scan_start(void)
{
    pthread_mutex_lock(&s_lock);
    s_scan_mask |= SCAN_SPD;
    s_scan_deadline_ms = rpi_tick_ms() + 12000U;
    pthread_mutex_unlock(&s_lock);
}
void ble_speed_scan_stop(void)
{
    pthread_mutex_lock(&s_lock);
    s_scan_mask &= ~SCAN_SPD;
    pthread_mutex_unlock(&s_lock);
}
void ble_speed_bind(const uint8_t a[6], uint8_t t)
{
    pthread_mutex_lock(&s_lock);
    memset(&s_spd, 0, sizeof s_spd);
    memcpy(s_spd.addr, a, 6);
    s_spd.addr_type = t;
    s_spd.bound = true;
    addr_to_mac(a, s_spd.mac_str);
    mac_to_dev_path(s_spd.mac_str, s_spd.dev_path);
    s_spd_have_prev = false;
    s_spd_last_d_revs = 0;
    s_spd_last_d_1024 = 0;
    s_scan_mask &= ~SCAN_SPD;
    save_bindings_locked();
    fprintf(stderr, "rpi_ble_central: bound SPEED -> %s\n", s_spd.mac_str);
    pthread_mutex_unlock(&s_lock);
}
void ble_speed_forget(void)
{
    pthread_mutex_lock(&s_lock);
    s_spd.bound = false;
    s_spd.need_disconnect = s_spd.connected;
    s_spd.connected = false;
    s_spd.subscribed = false;
    s_spd.tx_chr_path[0] = '\0';
    s_spd_have_prev = false;
    save_bindings_locked();
    fprintf(stderr, "rpi_ble_central: forgot SPEED\n");
    pthread_mutex_unlock(&s_lock);
}
bool ble_speed_is_bound(void)
{
    pthread_mutex_lock(&s_lock);
    bool b = s_spd.bound;
    pthread_mutex_unlock(&s_lock);
    return b;
}
void ble_speed_get(ble_speed_state_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    uint32_t now = rpi_tick_ms();
    pthread_mutex_lock(&s_lock);
    out->scanning        = (s_scan_mask & SCAN_SPD) != 0;
    out->bound           = s_spd.bound;
    out->connected       = s_spd.connected && s_spd.subscribed;
    out->total_revs      = s_spd_total_revs;
    out->last_delta_revs = s_spd_last_d_revs;
    out->last_delta_1024 = s_spd_last_d_1024;
    out->age_ms          = s_spd.last_rx_ms ? (now - s_spd.last_rx_ms) : UINT32_MAX;
    out->rev_age_ms      = s_spd_rev_rx_ms ? (now - s_spd_rev_rx_ms) : UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
    out->battery = 0xFF;
}

#ifdef RPI_UNIT_TEST
void rpi_ble_test_reset(void)
{
    pthread_mutex_lock(&s_lock);
    memset(&s_bms, 0, sizeof s_bms);
    memset(&s_vesc, 0, sizeof s_vesc);
    memset(&s_pas, 0, sizeof s_pas);
    memset(&s_bms_telem, 0, sizeof s_bms_telem);
    s_bms_telem.soc = NAN;
    s_bms_telem.remaining_ah = NAN;
    s_bms_telem.full_ah = NAN;
    s_bms_telem.temp1 = s_bms_telem.temp2 = s_bms_telem.temp_mos = NAN;
    s_bms_telem.soh = NAN;
    s_jk_len = 0;
    s_vesc_rx_len = 0;
    s_pas_centi_rpm = 0;
    s_scan_mask = 0;
    pthread_mutex_unlock(&s_lock);
}

void rpi_ble_test_jk_feed(const uint8_t *data, size_t len)
{
    jk_feed_bytes(data, len);
}

void rpi_ble_test_vesc_feed(const uint8_t *data, size_t len)
{
    vesc_ble_feed_bytes(data, len);
}

void rpi_ble_test_set_pas_sample(bool bound, bool connected, bool subscribed,
                                 int16_t centi_rpm, uint32_t rx_ms)
{
    pthread_mutex_lock(&s_lock);
    s_pas.bound      = bound;
    s_pas.connected  = connected;
    s_pas.subscribed = subscribed;
    s_pas.last_rx_ms = rx_ms;
    s_pas_centi_rpm  = centi_rpm;
    pthread_mutex_unlock(&s_lock);
}
#endif
