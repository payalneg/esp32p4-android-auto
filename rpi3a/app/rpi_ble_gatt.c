#define _DEFAULT_SOURCE
#include "rpi_ble_gatt.h"
#include "rpi_aa_identity.h"
#include "rpi_ota.h"
#include "rpi_vesc.h"
#include "ble_nav.h"
#include "custom.h"
#include "notif_bridge.h"
#include "pal_time.h"
#include "lvgl/lvgl.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef RPI_HAVE_DBUS
#include <dbus/dbus.h>
#include "rpi_ble_ready.h"
#endif

static pthread_mutex_t s_ui_mtx = PTHREAD_MUTEX_INITIALIZER;
static volatile bool   s_running = false;
static atomic_bool     s_connected = false;
static bool            s_connected_dirty = true;
static char            s_music_text[160];
static bool            s_music_dirty = false;
static char            s_nav_text[160];
static bool            s_nav_dirty = false;

/* ---------- notif_bridge.h shared state (consumed by main/notif_toast.c) ---------- */
#define NOTIF_RING_SIZE  20
#define NOTIF_ICON_CACHE 10
#define OUT_CMD_Q_SIZE   16
#define PHONE_CLOCK_TTL_US (30LL * 1000LL * 1000LL)

typedef struct {
    uint32_t hash;
    uint32_t last_used;
    size_t   len;
    uint8_t *data;
} icon_slot_t;

typedef struct {
    uint8_t  op;
    uint32_t arg;
} out_cmd_t;

static notif_msg_t   s_ring[NOTIF_RING_SIZE];
static size_t        s_ring_count = 0;
static uint32_t      s_inbox_seq = 0;
static media_state_t s_media;
static icon_slot_t   s_icons[NOTIF_ICON_CACHE];
static uint32_t      s_lru_tick = 0;
static int8_t        s_clock_hour = -1;
static int8_t        s_clock_min  = -1;
static int64_t       s_clock_seen_us = 0;

static out_cmd_t     s_out_q[OUT_CMD_Q_SIZE];
static size_t        s_out_head = 0, s_out_tail = 0;
static bool          s_nb_out_notify = false;

#define NAV_NOTIFY_Q_SIZE 16
typedef struct {
    uint8_t data[72];
    uint8_t len;
} nav_notify_item_t;
static nav_notify_item_t s_nav_q[NAV_NOTIFY_Q_SIZE];
static size_t s_nav_head = 0, s_nav_tail = 0;
static bool   s_nav_ctrl_notify = false;

#define OTA_NOTIFY_Q_SIZE 16
typedef struct {
    uint8_t data[16];
    uint8_t len;
} ota_notify_item_t;
static ota_notify_item_t s_ota_q[OTA_NOTIFY_Q_SIZE];
static size_t s_ota_head = 0, s_ota_tail = 0;
static bool   s_ota_ctrl_notify = false;

static void on_ota_ble_notify(const uint8_t *data, size_t len)
{
    if (!data || len == 0 || len > sizeof(s_ota_q[0].data)) return;
    pthread_mutex_lock(&s_ui_mtx);
    size_t next = (s_ota_head + 1) % OTA_NOTIFY_Q_SIZE;
    if (next != s_ota_tail) {
        memcpy(s_ota_q[s_ota_head].data, data, len);
        s_ota_q[s_ota_head].len = (uint8_t)len;
        s_ota_head = next;
    }
    pthread_mutex_unlock(&s_ui_mtx);
}

#define NUS_TX_Q_SIZE 32
typedef struct {
    uint8_t data[240];
    uint16_t len;
} nus_tx_item_t;
static nus_tx_item_t s_nus_q[NUS_TX_Q_SIZE];
static size_t s_nus_head = 0, s_nus_tail = 0;
static bool   s_nus_tx_notify = false;

void rpi_ble_gatt_notify_nus_tx(const uint8_t *data, size_t len)
{
    if (!data || len == 0) return;
    size_t off = 0;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > sizeof(s_nus_q[0].data)) chunk = sizeof(s_nus_q[0].data);
        pthread_mutex_lock(&s_ui_mtx);
        size_t next = (s_nus_head + 1) % NUS_TX_Q_SIZE;
        if (next != s_nus_tail) {
            memcpy(s_nus_q[s_nus_head].data, data + off, chunk);
            s_nus_q[s_nus_head].len = (uint16_t)chunk;
            s_nus_head = next;
        }
        pthread_mutex_unlock(&s_ui_mtx);
        off += chunk;
    }
}

void rpi_ble_gatt_notify_nav_ctrl(const uint8_t *data, size_t len)
{
    if (!data || len == 0 || len > sizeof(s_nav_q[0].data)) return;
    pthread_mutex_lock(&s_ui_mtx);
    size_t next = (s_nav_head + 1) % NAV_NOTIFY_Q_SIZE;
    if (next != s_nav_tail) {
        memcpy(s_nav_q[s_nav_head].data, data, len);
        s_nav_q[s_nav_head].len = (uint8_t)len;
        s_nav_head = next;
    }
    pthread_mutex_unlock(&s_ui_mtx);
}

static icon_slot_t *icon_find_locked(uint32_t hash)
{
    for (size_t i = 0; i < NOTIF_ICON_CACHE; i++) {
        if (s_icons[i].hash == hash && s_icons[i].data) return &s_icons[i];
    }
    return NULL;
}

static icon_slot_t *icon_alloc_slot_locked(void)
{
    icon_slot_t *empty = NULL, *oldest = NULL;
    for (size_t i = 0; i < NOTIF_ICON_CACHE; i++) {
        if (!s_icons[i].data) { empty = &s_icons[i]; break; }
        if (!oldest || s_icons[i].last_used < oldest->last_used) {
            oldest = &s_icons[i];
        }
    }
    icon_slot_t *slot = empty ? empty : oldest;
    if (slot && slot->data) {
        free(slot->data);
        slot->data = NULL;
        slot->hash = 0;
        slot->len = 0;
    }
    return slot;
}

static media_state_t s_media;
static media_state_t s_media_ui;

const media_state_t *notif_bridge_get_media(void)
{
    pthread_mutex_lock(&s_ui_mtx);
    s_media_ui = s_media;
    pthread_mutex_unlock(&s_ui_mtx);
    return &s_media_ui;
}

size_t notif_bridge_recent(notif_msg_t *out, size_t max)
{
    if (!out || !max) return 0;
    pthread_mutex_lock(&s_ui_mtx);
    size_t n = s_ring_count < max ? s_ring_count : max;
    if (n > 0) {
        memcpy(out, &s_ring[s_ring_count - n], n * sizeof(notif_msg_t));
    }
    pthread_mutex_unlock(&s_ui_mtx);
    return n;
}

uint32_t notif_bridge_inbox_seq(void)
{
    pthread_mutex_lock(&s_ui_mtx);
    uint32_t seq = s_inbox_seq;
    pthread_mutex_unlock(&s_ui_mtx);
    return seq;
}

bool notif_bridge_get_phone_time(int *hour, int *minute)
{
    pthread_mutex_lock(&s_ui_mtx);
    int8_t h = s_clock_hour, m = s_clock_min;
    int64_t seen = s_clock_seen_us;
    pthread_mutex_unlock(&s_ui_mtx);
    if (seen == 0 || h < 0 || m < 0) return false;
    if (pal_time_us() - seen > PHONE_CLOCK_TTL_US) return false;
    if (hour)   *hour   = h;
    if (minute) *minute = m;
    return true;
}

/* UI-thread-owned pinned copies so dbus_ble_thread LRU eviction can never
 * free a buffer while LVGL is decoding or rendering it (1 for toast, 1 for art). */
static struct {
    uint32_t hash;
    size_t   len;
    size_t   cap;
    uint8_t *data;
} s_ui_icon_pin[2];
static unsigned s_ui_icon_next = 0;

const uint8_t *notif_bridge_get_icon(uint32_t hash, size_t *out_len)
{
    if (out_len) *out_len = 0;
    if (hash == 0) return NULL;
    for (unsigned i = 0; i < 2; i++) {
        if (s_ui_icon_pin[i].hash == hash && s_ui_icon_pin[i].data && s_ui_icon_pin[i].len > 0) {
            if (out_len) *out_len = s_ui_icon_pin[i].len;
            return s_ui_icon_pin[i].data;
        }
    }

    unsigned dst = s_ui_icon_next & 1u;
    pthread_mutex_lock(&s_ui_mtx);
    icon_slot_t *slot = icon_find_locked(hash);
    if (!slot || !slot->data || slot->len == 0) {
        pthread_mutex_unlock(&s_ui_mtx);
        return NULL;
    }
    slot->last_used = ++s_lru_tick;
    size_t len = slot->len;
    if (len > s_ui_icon_pin[dst].cap) {
        uint8_t *nb = (uint8_t *)realloc(s_ui_icon_pin[dst].data, len);
        if (!nb) {
            pthread_mutex_unlock(&s_ui_mtx);
            return NULL;
        }
        s_ui_icon_pin[dst].data = nb;
        s_ui_icon_pin[dst].cap = len;
    }
    memcpy(s_ui_icon_pin[dst].data, slot->data, len);
    s_ui_icon_pin[dst].len = len;
    s_ui_icon_pin[dst].hash = hash;
    pthread_mutex_unlock(&s_ui_mtx);

    s_ui_icon_next ^= 1u;
    if (out_len) *out_len = len;
    return s_ui_icon_pin[dst].data;
}

void notif_bridge_send_cmd(notif_op_t op, uint32_t arg)
{
    pthread_mutex_lock(&s_ui_mtx);
    size_t next = (s_out_head + 1) % OUT_CMD_Q_SIZE;
    if (next != s_out_tail) {
        s_out_q[s_out_head].op = (uint8_t)op;
        s_out_q[s_out_head].arg = arg;
        s_out_head = next;
    }
    pthread_mutex_unlock(&s_ui_mtx);
}

void notif_bridge_send_fw_choice(uint8_t choice)
{
    (void)choice;
}

static void set_connected(bool on)
{
    bool dropped = false;
    pthread_mutex_lock(&s_ui_mtx);
    if (atomic_load(&s_connected) != on) {
        atomic_store(&s_connected, on);
        s_connected_dirty = true;
        if (!on) {
            s_music_text[0] = '\0';
            s_music_dirty = true;
            s_nb_out_notify = false;
            s_ota_ctrl_notify = false;
            s_nav_ctrl_notify = false;
            s_nus_tx_notify = false;
            dropped = true;
        }
        fprintf(stderr, "rpi_ble: connection state -> %s\n", on ? "CONNECTED" : "DISCONNECTED");
    }
    pthread_mutex_unlock(&s_ui_mtx);
    /* Call outside s_ui_mtx to avoid ABBA deadlock with rpi_ble_nav's s_mtx. */
    if (dropped) {
        ble_nav_on_disconnect();
    }
}

static void set_music(const char *txt)
{
    pthread_mutex_lock(&s_ui_mtx);
    snprintf(s_music_text, sizeof(s_music_text), "%s", txt ? txt : "");
    s_music_dirty = true;
    pthread_mutex_unlock(&s_ui_mtx);
}

static void ui_ble_timer_cb(lv_timer_t *t)
{
    (void)t;
    bool conn_dirty = false, conn_val = false;
    bool music_dirty = false;
    char music_buf[160];
    bool nav_dirty = false;
    char nav_buf[160];

    pthread_mutex_lock(&s_ui_mtx);
    if (s_connected_dirty) {
        conn_dirty = true;
        conn_val = atomic_load(&s_connected);
        s_connected_dirty = false;
    }
    if (s_music_dirty) {
        music_dirty = true;
        snprintf(music_buf, sizeof(music_buf), "%s", s_music_text);
        s_music_dirty = false;
    }
    if (s_nav_dirty) {
        nav_dirty = true;
        snprintf(nav_buf, sizeof(nav_buf), "%s", s_nav_text);
        s_nav_dirty = false;
    }
    pthread_mutex_unlock(&s_ui_mtx);

    if (conn_dirty) {
        update_ble_status(conn_val);
    }
    if (music_dirty) {
        update_music_text(music_buf);
    }
    if (nav_dirty) {
        update_navigation_text(nav_buf);
    }
}

#ifdef RPI_HAVE_DBUS

/* ---------- Notif Bridge chunk reassembly & TLV parser (matches main/notif_bridge.c) ---------- */
#define CHUNK_HDR_LEN    8
#define CHUNK_FLAG_START 0x01
#define CHUNK_FLAG_END   0x02
#define PDU_TYPE_NOTIF   1
#define PDU_TYPE_MEDIA   2
#define PDU_TYPE_ICON    3
#define PDU_TYPE_ART     4
#define PDU_TYPE_CMD     5
#define REASM_MAX_BODY   (192 * 1024)

/* Notifications must not wait behind multi-second artwork. Two bounded
 * reassembly slots; v1 senders using a single stream are still valid. */
struct nb_rx {
    uint8_t *buf;
    uint32_t cap, expected, got;
    uint16_t seq;
    uint8_t type;
    bool active;
};
static uint8_t s_bulk[REASM_MAX_BODY], s_urgent[16384];
static struct nb_rx s_body = {.buf=s_bulk, .cap=sizeof s_bulk};
static struct nb_rx s_text = {.buf=s_urgent, .cap=sizeof s_urgent};

static uint16_t rd_u16_le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64_le(const uint8_t *p)
{
    return (uint64_t)rd_u32_le(p) | ((uint64_t)rd_u32_le(p + 4) << 32);
}

static void wr_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void copy_tlv_str(char *dst, size_t dst_sz, const uint8_t *src, uint32_t len)
{
    if (dst_sz == 0) return;
    size_t n = len < (dst_sz - 1) ? len : (dst_sz - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void handle_media_pdu(const uint8_t *body, uint32_t total)
{
    media_state_t m = {0};
    uint32_t off = 0;
    while (off + 5 <= total) {
        uint8_t tag = body[off];
        uint32_t len = rd_u32_le(body + off + 1);
        off += 5;
        if (len > total - off) break;
        switch (tag) {
            case 1: copy_tlv_str(m.title, sizeof(m.title), body + off, len); break;
            case 2: copy_tlv_str(m.artist, sizeof(m.artist), body + off, len); break;
            case 3: copy_tlv_str(m.album, sizeof(m.album), body + off, len); break;
            case 4: if (len >= 4) m.duration_ms = rd_u32_le(body + off); break;
            case 5: if (len >= 4) m.position_ms = rd_u32_le(body + off); break;
            case 6: if (len >= 1) m.is_playing = (body[off] != 0); break;
            case 7: if (len >= 4) m.album_art_hash = rd_u32_le(body + off); break;
            case 8: copy_tlv_str(m.source_app, sizeof(m.source_app), body + off, len); break;
        }
        off += len;
    }

    pthread_mutex_lock(&s_ui_mtx);
    s_media = m;
    pthread_mutex_unlock(&s_ui_mtx);

    char combined[160];
    if (m.title[0] && m.artist[0]) {
        snprintf(combined, sizeof(combined), "%s — %s", m.title, m.artist);
    } else if (m.title[0]) {
        snprintf(combined, sizeof(combined), "%s", m.title);
    } else {
        combined[0] = '\0';
    }
    fprintf(stderr, "rpi_ble: media \"%s\" play=%d art=0x%08x\n",
            combined, m.is_playing ? 1 : 0, (unsigned)m.album_art_hash);
    set_music(combined);
}

static void handle_notif_pdu(const uint8_t *body, uint32_t total)
{
    notif_msg_t n = {0};
    uint32_t off = 0;
    while (off + 5 <= total) {
        uint8_t tag = body[off];
        uint32_t len = rd_u32_le(body + off + 1);
        off += 5;
        if (len > total - off) break;
        switch (tag) {
            case 1: if (len >= 4) n.id = rd_u32_le(body + off); break;
            case 2: copy_tlv_str(n.package, sizeof(n.package), body + off, len); break;
            case 3: copy_tlv_str(n.app_name, sizeof(n.app_name), body + off, len); break;
            case 4: copy_tlv_str(n.title, sizeof(n.title), body + off, len); break;
            case 5: copy_tlv_str(n.text, sizeof(n.text), body + off, len); break;
            case 6: if (len >= 8) n.posted_at_ms = rd_u64_le(body + off); break;
            case 7: if (len >= 4) n.icon_hash = rd_u32_le(body + off); break;
            case 8: if (len >= 1) n.removed = (body[off] != 0); break;
            case 9: n.is_navigation = (len == 10 && memcmp(body + off, "navigation", 10) == 0); break;
        }
        off += len;
    }

    pthread_mutex_lock(&s_ui_mtx);
    if (n.removed) {
        size_t w = 0;
        for (size_t r = 0; r < s_ring_count; r++) {
            if (s_ring[r].id != n.id) {
                if (w != r) s_ring[w] = s_ring[r];
                w++;
            }
        }
        s_ring_count = w;
    } else {
        if (s_ring_count == NOTIF_RING_SIZE) {
            memmove(&s_ring[0], &s_ring[1], sizeof(s_ring[0]) * (NOTIF_RING_SIZE - 1));
            s_ring_count--;
        }
        s_ring[s_ring_count++] = n;
        s_inbox_seq++;
        if (n.is_navigation) {
            snprintf(s_nav_text, sizeof(s_nav_text), "%s%s%s",
                     n.title, (n.title[0] && n.text[0]) ? " — " : "", n.text);
            s_nav_dirty = true;
        }
    }
    pthread_mutex_unlock(&s_ui_mtx);

    fprintf(stderr, "rpi_ble: notif %s [%s] %s: %s (icon=0x%08x)\n",
            n.removed ? "REM" : "NEW", n.app_name, n.title, n.text, (unsigned)n.icon_hash);
}

static void handle_icon_pdu(const uint8_t *body, uint32_t total)
{
    uint32_t hash = 0;
    const uint8_t *png = NULL;
    uint32_t png_len = 0;
    uint32_t off = 0;
    while (off + 5 <= total) {
        uint8_t tag = body[off];
        uint32_t len = rd_u32_le(body + off + 1);
        off += 5;
        if (len > total - off) break;
        if (tag == 1 && len >= 4) hash = rd_u32_le(body + off);
        else if (tag == 2) { png = body + off; png_len = len; }
        off += len;
    }
    if (!png || !png_len || !hash) return;

    pthread_mutex_lock(&s_ui_mtx);
    icon_slot_t *existing = icon_find_locked(hash);
    icon_slot_t *slot = existing ? existing : icon_alloc_slot_locked();
    if (slot) {
        if (!existing) {
            slot->data = (uint8_t *)malloc(png_len);
            if (slot->data) {
                memcpy(slot->data, png, png_len);
                slot->len = png_len;
                slot->hash = hash;
            }
        }
        if (slot->data) {
            slot->last_used = ++s_lru_tick;
        }
    }
    pthread_mutex_unlock(&s_ui_mtx);
    fprintf(stderr, "rpi_ble: icon hash=0x%08x len=%u\n", (unsigned)hash, (unsigned)png_len);
}

static void feed_nb_in(const uint8_t *chunk, size_t chunk_len)
{
    set_connected(true);
    if (chunk_len < CHUNK_HDR_LEN) return;

    uint8_t  type  = chunk[0];
    uint8_t  flags = chunk[1];
    uint16_t seq   = rd_u16_le(chunk + 2);
    uint32_t total = rd_u32_le(chunk + 4);
    const uint8_t *payload = chunk + CHUNK_HDR_LEN;
    size_t plen = chunk_len - CHUNK_HDR_LEN;

    struct nb_rx *rx = (type == PDU_TYPE_NOTIF || type == PDU_TYPE_MEDIA) ? &s_text : &s_body;
    if (flags & CHUNK_FLAG_START) {
        rx->active = total <= rx->cap;
        rx->type = type;
        rx->seq = seq;
        rx->expected = total;
        rx->got = 0;
    }
    if (!rx->active || rx->type != type || rx->seq != seq) return;
    if (plen > rx->expected - rx->got) {
        rx->active = false;
        return;
    }
    memcpy(rx->buf + rx->got, payload, plen);
    rx->got += (uint32_t)plen;
    if (!(flags & CHUNK_FLAG_END)) return;
    rx->active = false;
    if (rx->got != rx->expected) {
        fprintf(stderr, "rpi_ble: incomplete type=%u seq=%u %u/%u\n",
                type, seq, rx->got, rx->expected);
        return;
    }
    if (type == PDU_TYPE_MEDIA) handle_media_pdu(rx->buf, rx->got);
    else if (type == PDU_TYPE_NOTIF) handle_notif_pdu(rx->buf, rx->got);
    else if (type == PDU_TYPE_ICON || type == PDU_TYPE_ART) handle_icon_pdu(rx->buf, rx->got);
}

/* ---------- GATT Table Definition ---------- */
typedef struct {
    const char *path;
    const char *svc_path;
    const char *uuid;
    const char *flags[4];
} gatt_chr_def_t;

typedef struct {
    const char *path;
    const char *uuid;
} gatt_svc_def_t;

#define APP_ROOT "/com/supervesc/gatt"
#define ADV_PATH "/com/supervesc/adv0"

static const gatt_svc_def_t s_services[] = {
    { APP_ROOT "/svc0", "6e400001-b5a3-f393-e0a9-e50e24dcca9e" }, /* NUS */
    { APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0001" }, /* Notif Bridge */
};

static const gatt_chr_def_t s_chars[] = {
    /* NUS */
    { APP_ROOT "/svc0/chr0", APP_ROOT "/svc0", "6e400002-b5a3-f393-e0a9-e50e24dcca9e", { "write", "write-without-response", NULL } },
    { APP_ROOT "/svc0/chr1", APP_ROOT "/svc0", "6e400003-b5a3-f393-e0a9-e50e24dcca9e", { "notify", NULL } },
    /* Notif Bridge */
    { APP_ROOT "/svc1/chr0",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0002", { "write", "write-without-response", NULL } },
    { APP_ROOT "/svc1/chr1",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0003", { "notify", NULL } },
    { APP_ROOT "/svc1/chr2",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0004", { "read", "notify", NULL } },
    { APP_ROOT "/svc1/chr3",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0005", { "write", "write-without-response", NULL } },
    { APP_ROOT "/svc1/chr4",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0006", { "read", "write", "notify", NULL } },
    { APP_ROOT "/svc1/chr5",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0007", { "write", "notify", NULL } },
    { APP_ROOT "/svc1/chr6",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0008", { "write-without-response", NULL } },
    { APP_ROOT "/svc1/chr7",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0009", { "write", "notify", NULL } },
    { APP_ROOT "/svc1/chr8",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000a", { "write-without-response", "notify", NULL } },
    { APP_ROOT "/svc1/chr9",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000b", { "write", "notify", NULL } },
    { APP_ROOT "/svc1/chr10", APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000c", { "write-without-response", NULL } },
    { APP_ROOT "/svc1/chr11", APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000d", { "read", "notify", NULL } },
    { APP_ROOT "/svc1/chr12", APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000e", { "write", "notify", NULL } },
    { APP_ROOT "/svc1/chr13", APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0020", { "read", "write", NULL } },
};

/* ---------- D-Bus Helpers ---------- */
static void append_dict_string(DBusMessageIter *dict, const char *key, const char *val)
{
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &val);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void append_dict_objpath(DBusMessageIter *dict, const char *key, const char *path)
{
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "o", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_OBJECT_PATH, &path);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void append_dict_bool(DBusMessageIter *dict, const char *key, dbus_bool_t val)
{
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &val);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void append_dict_str_array(DBusMessageIter *dict, const char *key, const char *const *arr)
{
    DBusMessageIter entry, var, array;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "as", &var);
    dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "s", &array);
    for (int i = 0; arr[i] != NULL; i++) {
        dbus_message_iter_append_basic(&array, DBUS_TYPE_STRING, &arr[i]);
    }
    dbus_message_iter_close_container(&var, &array);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void append_service_props(DBusMessageIter *props, const gatt_svc_def_t *s)
{
    append_dict_string(props, "UUID", s->uuid);
    append_dict_bool(props, "Primary", TRUE);
}

static int s_nav_write_fd = -1;
static int s_ota_write_fd = -1;

static void close_acquire_fd(int *pfd)
{
    if (*pfd >= 0) {
        close(*pfd);
        *pfd = -1;
    }
}

static void drain_acquire_write_fds(void)
{
    uint8_t buf[600];
    if (s_nav_write_fd >= 0) {
        for (;;) {
            ssize_t n = recv(s_nav_write_fd, buf, sizeof(buf), MSG_DONTWAIT);
            if (n > 0) {
                ble_nav_data_write(buf, (uint16_t)n);
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                close_acquire_fd(&s_nav_write_fd);
                break;
            } else {
                break;
            }
        }
    }
    if (s_ota_write_fd >= 0) {
        for (;;) {
            ssize_t n = recv(s_ota_write_fd, buf, sizeof(buf), MSG_DONTWAIT);
            if (n > 0) {
                rpi_ota_ble_data_write(buf, (size_t)n);
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                close_acquire_fd(&s_ota_write_fd);
                break;
            } else {
                break;
            }
        }
    }
}

static void append_char_props(DBusMessageIter *props, const gatt_chr_def_t *c)
{
    append_dict_string(props, "UUID", c->uuid);
    append_dict_objpath(props, "Service", c->svc_path);
    append_dict_str_array(props, "Flags", c->flags);
    if (strcmp(c->path, APP_ROOT "/svc1/chr10") == 0 ||
        strcmp(c->path, APP_ROOT "/svc1/chr6") == 0) {
        append_dict_bool(props, "WriteAcquired", FALSE);
    }
}

static void append_adv_props(DBusMessageIter *props)
{
    static const char *const uuids[] = { "6e400001-b5a3-f393-e0a9-e50e24dcca9e", NULL };
    append_dict_string(props, "Type", "peripheral");
    append_dict_str_array(props, "ServiceUUIDs", uuids);
    char name[64];
    rpi_aa_identity(name, sizeof name);
    append_dict_string(props, "LocalName", name);
    append_dict_bool(props, "Discoverable", TRUE);
}

static DBusHandlerResult on_dbus_message(DBusConnection *conn, DBusMessage *msg, void *user_data)
{
    (void)user_data;

    /* Device1.Connected also changes for PAS and BMS. Track app subscriptions instead. */
    const char *path = dbus_message_get_path(msg);
    if (!path) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    /* 2. ObjectManager.GetManagedObjects for GattManager1.RegisterApplication */
    if (strcmp(path, APP_ROOT) == 0 &&
        dbus_message_is_method_call(msg, "org.freedesktop.DBus.ObjectManager", "GetManagedObjects")) {
        DBusMessage *reply = dbus_message_new_method_return(msg);
        DBusMessageIter root, objs;
        dbus_message_iter_init_append(reply, &root);
        dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "{oa{sa{sv}}}", &objs);

        for (size_t i = 0; i < sizeof(s_services) / sizeof(s_services[0]); i++) {
            DBusMessageIter obj_e, ifaces, if_e, props;
            const char *ifname = "org.bluez.GattService1";
            dbus_message_iter_open_container(&objs, DBUS_TYPE_DICT_ENTRY, NULL, &obj_e);
            dbus_message_iter_append_basic(&obj_e, DBUS_TYPE_OBJECT_PATH, &s_services[i].path);
            dbus_message_iter_open_container(&obj_e, DBUS_TYPE_ARRAY, "{sa{sv}}", &ifaces);
            dbus_message_iter_open_container(&ifaces, DBUS_TYPE_DICT_ENTRY, NULL, &if_e);
            dbus_message_iter_append_basic(&if_e, DBUS_TYPE_STRING, &ifname);
            dbus_message_iter_open_container(&if_e, DBUS_TYPE_ARRAY, "{sv}", &props);
            append_service_props(&props, &s_services[i]);
            dbus_message_iter_close_container(&if_e, &props);
            dbus_message_iter_close_container(&ifaces, &if_e);
            dbus_message_iter_close_container(&obj_e, &ifaces);
            dbus_message_iter_close_container(&objs, &obj_e);
        }

        for (size_t i = 0; i < sizeof(s_chars) / sizeof(s_chars[0]); i++) {
            DBusMessageIter obj_e, ifaces, if_e, props;
            const char *ifname = "org.bluez.GattCharacteristic1";
            dbus_message_iter_open_container(&objs, DBUS_TYPE_DICT_ENTRY, NULL, &obj_e);
            dbus_message_iter_append_basic(&obj_e, DBUS_TYPE_OBJECT_PATH, &s_chars[i].path);
            dbus_message_iter_open_container(&obj_e, DBUS_TYPE_ARRAY, "{sa{sv}}", &ifaces);
            dbus_message_iter_open_container(&ifaces, DBUS_TYPE_DICT_ENTRY, NULL, &if_e);
            dbus_message_iter_append_basic(&if_e, DBUS_TYPE_STRING, &ifname);
            dbus_message_iter_open_container(&if_e, DBUS_TYPE_ARRAY, "{sv}", &props);
            append_char_props(&props, &s_chars[i]);
            dbus_message_iter_close_container(&if_e, &props);
            dbus_message_iter_close_container(&ifaces, &if_e);
            dbus_message_iter_close_container(&obj_e, &ifaces);
            dbus_message_iter_close_container(&objs, &obj_e);
        }

        dbus_message_iter_close_container(&root, &objs);
        dbus_connection_send(conn, reply, NULL);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    /* 3. LEAdvertisement1 properties & Release */
    if (strcmp(path, ADV_PATH) == 0) {
        if (dbus_message_is_method_call(msg, "org.freedesktop.DBus.Properties", "GetAll")) {
            DBusMessage *reply = dbus_message_new_method_return(msg);
            DBusMessageIter root, props;
            dbus_message_iter_init_append(reply, &root);
            dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "{sv}", &props);
            append_adv_props(&props);
            dbus_message_iter_close_container(&root, &props);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_method_call(msg, "org.bluez.LEAdvertisement1", "Release")) {
            DBusMessage *reply = dbus_message_new_method_return(msg);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
    }

    /* 4. GattCharacteristic1 WriteValue / ReadValue / StartNotify / StopNotify */
    if (strncmp(path, APP_ROOT "/svc", strlen(APP_ROOT "/svc")) == 0) {
        if (dbus_message_is_method_call(msg, "org.bluez.GattCharacteristic1", "AcquireWrite")) {
            uint16_t mtu = 517;
            DBusMessageIter it, dict;
            if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
                dbus_message_iter_recurse(&it, &dict);
                while (dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY) {
                    DBusMessageIter ent, var;
                    const char *k = NULL;
                    dbus_message_iter_recurse(&dict, &ent);
                    dbus_message_iter_get_basic(&ent, &k);
                    if (k && strcmp(k, "mtu") == 0 && dbus_message_iter_next(&ent)) {
                        dbus_message_iter_recurse(&ent, &var);
                        if (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_UINT16) {
                            dbus_message_iter_get_basic(&var, &mtu);
                        }
                    }
                    dbus_message_iter_next(&dict);
                }
            }
            int sv[2] = { -1, -1 };
            if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sv) == 0) {
                int rcvbuf = 262144;
                setsockopt(sv[0], SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
                setsockopt(sv[1], SOL_SOCKET, SO_SNDBUF, &rcvbuf, sizeof(rcvbuf));
                if (strcmp(path, APP_ROOT "/svc1/chr10") == 0) {
                    close_acquire_fd(&s_nav_write_fd);
                    s_nav_write_fd = sv[0];
                } else if (strcmp(path, APP_ROOT "/svc1/chr6") == 0) {
                    close_acquire_fd(&s_ota_write_fd);
                    s_ota_write_fd = sv[0];
                } else {
                    close(sv[0]);
                    sv[0] = -1;
                }
                set_connected(true);
                fprintf(stderr, "rpi_ble: AcquireWrite %s mtu=%u (direct socket)\n", path, (unsigned)mtu);
                DBusMessage *reply = dbus_message_new_method_return(msg);
                int fd_arg = sv[1];
                dbus_uint16_t mtu_arg = mtu;
                dbus_message_append_args(reply,
                    DBUS_TYPE_UNIX_FD, &fd_arg,
                    DBUS_TYPE_UINT16, &mtu_arg,
                    DBUS_TYPE_INVALID);
                dbus_connection_send(conn, reply, NULL);
                dbus_connection_flush(conn);
                dbus_message_unref(reply);
                close(sv[1]);
                return DBUS_HANDLER_RESULT_HANDLED;
            }
            DBusMessage *err = dbus_message_new_error(msg, "org.bluez.Error.Failed", "socketpair failed");
            dbus_connection_send(conn, err, NULL);
            dbus_message_unref(err);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_method_call(msg, "org.bluez.GattCharacteristic1", "WriteValue")) {
            DBusMessageIter it, arr;
            if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
                const uint8_t *bytes = NULL;
                int n = 0;
                dbus_message_iter_recurse(&it, &arr);
                dbus_message_iter_get_fixed_array(&arr, &bytes, &n);
                set_connected(true);
                if (bytes && n > 0) {
                    if (strcmp(path, APP_ROOT "/svc0/chr0") == 0) {
                        rpi_vesc_nus_rx(bytes, (size_t)n);
                    } else if (strcmp(path, APP_ROOT "/svc1/chr0") == 0) {
                        feed_nb_in(bytes, (size_t)n);
                    } else if (strcmp(path, APP_ROOT "/svc1/chr5") == 0) {
                        rpi_ota_ble_ctrl_write(bytes, (size_t)n);
                    } else if (strcmp(path, APP_ROOT "/svc1/chr6") == 0) {
                        rpi_ota_ble_data_write(bytes, (size_t)n);
                    } else if (strcmp(path, APP_ROOT "/svc1/chr9") == 0) {
                        ble_nav_ctrl_write(bytes, (uint16_t)n);
                    } else if (strcmp(path, APP_ROOT "/svc1/chr10") == 0) {
                        ble_nav_data_write(bytes, (uint16_t)n);
                    } else if (strcmp(path, APP_ROOT "/svc1/chr3") == 0 && n >= 2 &&
                               bytes[0] <= 23 && bytes[1] <= 59) {
                        pthread_mutex_lock(&s_ui_mtx);
                        s_clock_hour = (int8_t)bytes[0];
                        s_clock_min  = (int8_t)bytes[1];
                        s_clock_seen_us = pal_time_us();
                        pthread_mutex_unlock(&s_ui_mtx);
                    } else {
                        fprintf(stderr, "rpi_ble: WriteValue %s len=%d\n", path, n);
                    }
                }
            }
            DBusMessage *reply = dbus_message_new_method_return(msg);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_method_call(msg, "org.bluez.GattCharacteristic1", "ReadValue")) {
            DBusMessage *reply = dbus_message_new_method_return(msg);
            DBusMessageIter root, arr;
            uint8_t buf[160] = {0};
            int len = 1;
            if (strcmp(path, APP_ROOT "/svc1/chr4") == 0) {
                /* NB_OTA_INFO (0006): "<ip>\n<port>\n<ssid>\n<password>\n<version>\n<board-model>" */
                char ssid[64] = "AAHU-RPI3";
                char pass[64] = "12345678";
                FILE *f = fopen("/etc/vesc-display/aa-wifi.conf", "r");
                if (f) {
                    char line[128];
                    while (fgets(line, sizeof(line), f)) {
                        size_t l = strlen(line);
                        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
                        if (strncmp(line, "SSID=", 5) == 0 && line[5]) {
                            snprintf(ssid, sizeof(ssid), "%s", line + 5);
                        } else if (strncmp(line, "PASS=", 5) == 0 && line[5]) {
                            snprintf(pass, sizeof(pass), "%s", line + 5);
                        } else if (strncmp(line, "PASSWORD=", 9) == 0 && line[9]) {
                            snprintf(pass, sizeof(pass), "%s", line + 9);
                        }
                    }
                    fclose(f);
                }
                const char *ver =
#ifdef RPI_APP_VERSION
                    RPI_APP_VERSION;
#else
                    "1.4.4-rpi3a";
#endif
                int n = snprintf((char *)buf, sizeof(buf), "192.168.4.1\n80\n%s\n%s\n%s\nrpi3a",
                                 ssid, pass, ver);
                len = (n > 0 && n < (int)sizeof(buf)) ? n : (int)sizeof(buf) - 1;
            } else if (strcmp(path, APP_ROOT "/svc1/chr11") == 0) {
                /* NB_BATTERY (000D): [ver=1, flags, soc, rsv, u16 v*100, u16 ah*100] */
                int soc = -1;
                float v = 0.0f, rem = 0.0f;
                bool ok = false;
                rpi_vesc_get_battery_pack(&soc, &v, &rem, &ok);
                uint8_t flags = 0;
                if (ok && soc >= 0) flags |= 0x01;
                if (ok && v > 0.1f) flags |= 0x02;
                if (ok && rem > 0.0f) flags |= 0x04;
                uint16_t v100 = ok ? (uint16_t)(v * 100.0f + 0.5f) : 0;
                uint16_t a100 = ok ? (uint16_t)(rem * 100.0f + 0.5f) : 0;
                buf[0] = 1;
                buf[1] = flags;
                buf[2] = (soc >= 0 && soc <= 100) ? (uint8_t)soc : 0xFF;
                buf[3] = 0;
                buf[4] = (uint8_t)(v100 & 0xFF);
                buf[5] = (uint8_t)(v100 >> 8);
                buf[6] = (uint8_t)(a100 & 0xFF);
                buf[7] = (uint8_t)(a100 >> 8);
                len = 8;
            }
            const uint8_t *ptr = buf;
            dbus_message_iter_init_append(reply, &root);
            dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "y", &arr);
            dbus_message_iter_append_fixed_array(&arr, DBUS_TYPE_BYTE, &ptr, len);
            dbus_message_iter_close_container(&root, &arr);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_method_call(msg, "org.bluez.GattCharacteristic1", "StartNotify")) {
            set_connected(true);
            if (strcmp(path, APP_ROOT "/svc0/chr1") == 0) {
                pthread_mutex_lock(&s_ui_mtx);
                s_nus_tx_notify = true;
                pthread_mutex_unlock(&s_ui_mtx);
            } else if (strcmp(path, APP_ROOT "/svc1/chr1") == 0) {
                pthread_mutex_lock(&s_ui_mtx);
                s_nb_out_notify = true;
                pthread_mutex_unlock(&s_ui_mtx);
            } else if (strcmp(path, APP_ROOT "/svc1/chr5") == 0) {
                pthread_mutex_lock(&s_ui_mtx);
                s_ota_ctrl_notify = true;
                pthread_mutex_unlock(&s_ui_mtx);
            } else if (strcmp(path, APP_ROOT "/svc1/chr9") == 0) {
                pthread_mutex_lock(&s_ui_mtx);
                s_nav_ctrl_notify = true;
                pthread_mutex_unlock(&s_ui_mtx);
                ble_nav_notify_state();
            }
            DBusMessage *reply = dbus_message_new_method_return(msg);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_method_call(msg, "org.bluez.GattCharacteristic1", "StopNotify")) {
            if (strcmp(path, APP_ROOT "/svc0/chr1") == 0) {
                pthread_mutex_lock(&s_ui_mtx);
                s_nus_tx_notify = false;
                pthread_mutex_unlock(&s_ui_mtx);
            } else if (strcmp(path, APP_ROOT "/svc1/chr1") == 0) {
                pthread_mutex_lock(&s_ui_mtx);
                s_nb_out_notify = false;
                pthread_mutex_unlock(&s_ui_mtx);
            } else if (strcmp(path, APP_ROOT "/svc1/chr5") == 0) {
                pthread_mutex_lock(&s_ui_mtx);
                s_ota_ctrl_notify = false;
                pthread_mutex_unlock(&s_ui_mtx);
                rpi_ota_ble_on_disconnect();
            } else if (strcmp(path, APP_ROOT "/svc1/chr9") == 0) {
                pthread_mutex_lock(&s_ui_mtx);
                s_nav_ctrl_notify = false;
                pthread_mutex_unlock(&s_ui_mtx);
            }
            pthread_mutex_lock(&s_ui_mtx);
            bool subscribed = s_nus_tx_notify || s_nb_out_notify || s_ota_ctrl_notify || s_nav_ctrl_notify;
            pthread_mutex_unlock(&s_ui_mtx);
            set_connected(subscribed);
            DBusMessage *reply = dbus_message_new_method_return(msg);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
    }

    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static bool call_register_with_path(DBusConnection *conn, const char *iface,
                                    const char *method, const char *obj_path)
{
    DBusMessage *msg = dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", iface, method);
    if (!msg) return false;

    DBusMessageIter it, opts;
    dbus_message_iter_init_append(msg, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &obj_path);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &opts);
    dbus_message_iter_close_container(&it, &opts);

    DBusPendingCall *pending = NULL;
    if (!dbus_connection_send_with_reply(conn, msg, &pending, 5000) || !pending) {
        dbus_message_unref(msg);
        return false;
    }
    dbus_connection_flush(conn);
    dbus_message_unref(msg);

    /* Pump the D-Bus loop while waiting so BlueZ's GetManagedObjects / GetAll callbacks execute! */
    for (int i = 0; i < 100 && s_running && !dbus_pending_call_get_completed(pending); i++) {
        dbus_connection_read_write_dispatch(conn, 50);
    }

    bool ok = false;
    if (dbus_pending_call_get_completed(pending)) {
        DBusMessage *reply = dbus_pending_call_steal_reply(pending);
        if (reply) {
            if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_ERROR) {
                const char *emsg = NULL;
                dbus_message_get_args(reply, NULL, DBUS_TYPE_STRING, &emsg, DBUS_TYPE_INVALID);
                if (emsg && strstr(emsg, "Already Exists")) {
                    /* Already registered on this adapter — treat as active so the GATT loop
                     * proceeds immediately instead of spinning forever. */
                    fprintf(stderr, "rpi_ble: %s.%s already registered — active\n", iface, method);
                    ok = true;
                } else {
                    fprintf(stderr, "rpi_ble: %s.%s failed: %s\n", iface, method, emsg ? emsg : "error");
                }
            } else {
                ok = true;
            }
            dbus_message_unref(reply);
        }
    }
    dbus_pending_call_unref(pending);
    return ok;
}

static pthread_t s_tid;
static bool      s_started = false;

static void flush_outbound_cmds(DBusConnection *conn)
{
    while (true) {
        out_cmd_t cmd;
        bool has = false;
        bool can_notify = false;
        pthread_mutex_lock(&s_ui_mtx);
        can_notify = s_nb_out_notify;
        if (s_out_tail != s_out_head) {
            cmd = s_out_q[s_out_tail];
            s_out_tail = (s_out_tail + 1) % OUT_CMD_Q_SIZE;
            has = true;
        }
        pthread_mutex_unlock(&s_ui_mtx);
        if (!has) break;
        if (!can_notify) continue;

        uint8_t frame[CHUNK_HDR_LEN + 5];
        frame[0] = PDU_TYPE_CMD;
        frame[1] = CHUNK_FLAG_START | CHUNK_FLAG_END;
        frame[2] = 0;
        frame[3] = 0;
        wr_u32_le(&frame[4], 5);
        frame[CHUNK_HDR_LEN + 0] = cmd.op;
        wr_u32_le(&frame[CHUNK_HDR_LEN + 1], cmd.arg);

        DBusMessage *sig = dbus_message_new_signal(
            APP_ROOT "/svc1/chr1",
            "org.freedesktop.DBus.Properties",
            "PropertiesChanged");
        if (!sig) continue;

        const char *iface = "org.bluez.GattCharacteristic1";
        const char *key = "Value";
        const uint8_t *ptr = frame;
        DBusMessageIter it, dict, entry, var, arr, inv;
        dbus_message_iter_init_append(sig, &it);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
        dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "ay", &var);
        dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "y", &arr);
        dbus_message_iter_append_fixed_array(&arr, DBUS_TYPE_BYTE, &ptr, (int)sizeof(frame));
        dbus_message_iter_close_container(&var, &arr);
        dbus_message_iter_close_container(&entry, &var);
        dbus_message_iter_close_container(&dict, &entry);
        dbus_message_iter_close_container(&it, &dict);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &inv);
        dbus_message_iter_close_container(&it, &inv);

        dbus_connection_send(conn, sig, NULL);
        dbus_connection_flush(conn);
        dbus_message_unref(sig);
    }

    /* Flush queued OTA-CTRL (svc1/chr5, 0007) notifications */
    while (true) {
        ota_notify_item_t item;
        bool has = false;
        bool can_notify = false;
        pthread_mutex_lock(&s_ui_mtx);
        can_notify = s_ota_ctrl_notify;
        if (s_ota_tail != s_ota_head) {
            item = s_ota_q[s_ota_tail];
            s_ota_tail = (s_ota_tail + 1) % OTA_NOTIFY_Q_SIZE;
            has = true;
        }
        pthread_mutex_unlock(&s_ui_mtx);
        if (!has) break;
        if (!can_notify) continue;

        DBusMessage *sig = dbus_message_new_signal(
            APP_ROOT "/svc1/chr5",
            "org.freedesktop.DBus.Properties",
            "PropertiesChanged");
        if (!sig) continue;

        const char *iface = "org.bluez.GattCharacteristic1";
        const char *key = "Value";
        const uint8_t *ptr = item.data;
        DBusMessageIter it, dict, entry, var, arr, inv;
        dbus_message_iter_init_append(sig, &it);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
        dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "ay", &var);
        dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "y", &arr);
        dbus_message_iter_append_fixed_array(&arr, DBUS_TYPE_BYTE, &ptr, (int)item.len);
        dbus_message_iter_close_container(&var, &arr);
        dbus_message_iter_close_container(&entry, &var);
        dbus_message_iter_close_container(&dict, &entry);
        dbus_message_iter_close_container(&it, &dict);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &inv);
        dbus_message_iter_close_container(&it, &inv);
        dbus_connection_send(conn, sig, NULL);
        dbus_connection_flush(conn);
        dbus_message_unref(sig);
    }

    /* Flush queued NAV-CTRL (svc1/chr9, 000B) notifications */
    while (true) {
        nav_notify_item_t item;
        bool has = false;
        bool can_notify = false;
        pthread_mutex_lock(&s_ui_mtx);
        can_notify = s_nav_ctrl_notify;
        if (s_nav_tail != s_nav_head) {
            item = s_nav_q[s_nav_tail];
            s_nav_tail = (s_nav_tail + 1) % NAV_NOTIFY_Q_SIZE;
            has = true;
        }
        pthread_mutex_unlock(&s_ui_mtx);
        if (!has) break;
        if (!can_notify) continue;

        DBusMessage *sig = dbus_message_new_signal(
            APP_ROOT "/svc1/chr9",
            "org.freedesktop.DBus.Properties",
            "PropertiesChanged");
        if (!sig) continue;

        const char *iface = "org.bluez.GattCharacteristic1";
        const char *key = "Value";
        const uint8_t *ptr = item.data;
        DBusMessageIter it, dict, entry, var, arr, inv;
        dbus_message_iter_init_append(sig, &it);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
        dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "ay", &var);
        dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "y", &arr);
        dbus_message_iter_append_fixed_array(&arr, DBUS_TYPE_BYTE, &ptr, (int)item.len);
        dbus_message_iter_close_container(&var, &arr);
        dbus_message_iter_close_container(&entry, &var);
        dbus_message_iter_close_container(&dict, &entry);
        dbus_message_iter_close_container(&it, &dict);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &inv);
        dbus_message_iter_close_container(&it, &inv);

        dbus_connection_send(conn, sig, NULL);
        dbus_connection_flush(conn);
        dbus_message_unref(sig);
    }

    /* Flush queued NUS TX (svc0/chr1, 6e400003) notifications for VESC Tool */
    while (true) {
        nus_tx_item_t item;
        bool has = false;
        bool can_notify = false;
        pthread_mutex_lock(&s_ui_mtx);
        can_notify = s_nus_tx_notify;
        if (s_nus_tail != s_nus_head) {
            item = s_nus_q[s_nus_tail];
            s_nus_tail = (s_nus_tail + 1) % NUS_TX_Q_SIZE;
            has = true;
        }
        pthread_mutex_unlock(&s_ui_mtx);
        if (!has) break;
        if (!can_notify) continue;

        DBusMessage *sig = dbus_message_new_signal(
            APP_ROOT "/svc0/chr1",
            "org.freedesktop.DBus.Properties",
            "PropertiesChanged");
        if (!sig) continue;

        const char *iface = "org.bluez.GattCharacteristic1";
        const char *key = "Value";
        const uint8_t *ptr = item.data;
        DBusMessageIter it, dict, entry, var, arr, inv;
        dbus_message_iter_init_append(sig, &it);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
        dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "ay", &var);
        dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "y", &arr);
        dbus_message_iter_append_fixed_array(&arr, DBUS_TYPE_BYTE, &ptr, (int)item.len);
        dbus_message_iter_close_container(&var, &arr);
        dbus_message_iter_close_container(&entry, &var);
        dbus_message_iter_close_container(&dict, &entry);
        dbus_message_iter_close_container(&it, &dict);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &inv);
        dbus_message_iter_close_container(&it, &inv);

        dbus_connection_send(conn, sig, NULL);
        dbus_connection_flush(conn);
        dbus_message_unref(sig);
    }
}

static void *dbus_ble_thread(void *arg)
{
    (void)arg;
    DBusError err;
    dbus_error_init(&err);

    DBusConnection *conn = NULL;
    while (s_running && !conn) {
        conn = dbus_bus_get_private(DBUS_BUS_SYSTEM, &err);
        if (dbus_error_is_set(&err)) {
            dbus_error_free(&err);
            usleep(1000000);
        }
    }
    if (!conn) return NULL;

    dbus_connection_add_filter(conn, on_dbus_message, NULL, NULL);
    /* Wait until /org/bluez/hci0 is configured & ready, then register GATT + Advertisement.
     * Back off on failure (2s -> 5s -> 10s -> 15s) so repeated RegisterAdvertisement calls
     * never flood CYW43455 with HCI 0x200a (EBUSY) while BLE Central is scanning/connecting. */
    bool gatt_ok = false, adv_ok = false;
    while (s_running && !rpi_ble_powered(conn)) usleep(100000);
    int reg_fails = 0;
    while (s_running && (!gatt_ok || !adv_ok)) {
        if (!gatt_ok) {
            gatt_ok = call_register_with_path(conn, "org.bluez.GattManager1", "RegisterApplication", APP_ROOT);
            if (gatt_ok) fprintf(stderr, "rpi_ble: GATT application registered (NUS + Notif Bridge)\n");
        }
        if (gatt_ok && !adv_ok) {
            adv_ok = call_register_with_path(conn, "org.bluez.LEAdvertisingManager1", "RegisterAdvertisement", ADV_PATH);
            if (adv_ok) {
                char name[64];
                rpi_aa_identity(name, sizeof name);
                fprintf(stderr, "rpi_ble: BLE advertisement registered (%s + NUS)\n", name);
            }
        }
        if (!gatt_ok || !adv_ok) {
            int wait_ticks = 20; /* 2s */
            if (reg_fails == 1) wait_ticks = 50;       /* 5s */
            else if (reg_fails == 2) wait_ticks = 100; /* 10s */
            else if (reg_fails >= 3) wait_ticks = 150; /* 15s */
            if (reg_fails < 10) reg_fails++;
            for (int i = 0; i < wait_ticks && s_running; i++) {
                dbus_connection_read_write_dispatch(conn, 100);
                flush_outbound_cmds(conn);
            }
        }
    }

    while (s_running) {
        drain_acquire_write_fds();
        int wait_ms = (s_nav_write_fd >= 0 || s_ota_write_fd >= 0) ? 2 : 20;
        dbus_connection_read_write(conn, wait_ms);
        while (dbus_connection_dispatch(conn) == DBUS_DISPATCH_DATA_REMAINS) {
            drain_acquire_write_fds();
        }
        drain_acquire_write_fds();
        flush_outbound_cmds(conn);
    }
    close_acquire_fd(&s_nav_write_fd);
    close_acquire_fd(&s_ota_write_fd);

    /* Cleanly unregister BLE advertisement & GATT app so BlueZ drops ActiveInstances immediately. */
    if (adv_ok) {
        DBusMessage *m = dbus_message_new_method_call("org.bluez", "/org/bluez/hci0",
            "org.bluez.LEAdvertisingManager1", "UnregisterAdvertisement");
        if (m) {
            const char *p = ADV_PATH;
            dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &p, DBUS_TYPE_INVALID);
            DBusMessage *r = dbus_connection_send_with_reply_and_block(conn, m, 1000, NULL);
            if (r) dbus_message_unref(r);
            dbus_message_unref(m);
        }
    }
    if (gatt_ok) {
        DBusMessage *m = dbus_message_new_method_call("org.bluez", "/org/bluez/hci0",
            "org.bluez.GattManager1", "UnregisterApplication");
        if (m) {
            const char *p = APP_ROOT;
            dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &p, DBUS_TYPE_INVALID);
            DBusMessage *r = dbus_connection_send_with_reply_and_block(conn, m, 1000, NULL);
            if (r) dbus_message_unref(r);
            dbus_message_unref(m);
        }
    }
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    return NULL;
}
#endif /* RPI_HAVE_DBUS */

void rpi_ble_gatt_start(void)
{
    if (s_running) return;
    s_running = true;
    lv_timer_create(ui_ble_timer_cb, 50, NULL);

    rpi_ota_set_ble_notify_cb(on_ota_ble_notify);
#ifdef RPI_HAVE_DBUS
    if (pthread_create(&s_tid, NULL, dbus_ble_thread, NULL) == 0) {
        s_started = true;
    }
#else
    fprintf(stderr, "rpi_ble: built without libdbus-1\n");
#endif
}

void rpi_ble_gatt_stop(void)
{
    if (!s_running) return;
    s_running = false;
#ifdef RPI_HAVE_DBUS
    if (s_started) {
        pthread_join(s_tid, NULL);
        s_started = false;
    }
#endif
}

bool rpi_ble_gatt_is_connected(void)
{
    return atomic_load(&s_connected);
}
