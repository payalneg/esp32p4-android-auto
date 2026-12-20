/* Navigator frames from the phone — see ble_nav.h for the wire protocol.
 *
 * Shape follows ble_ota.c: the NimBLE host callback only validates and
 * memcpys, everything slow (JPEG decode, PPA scale) and every notification
 * happens on a dedicated worker task. Notifications must never be sent from
 * inside a GATT access callback. */

#include "ble_nav.h"
#include "boot_guard.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_cache.h"
#include "esp_private/esp_cache_private.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#if CONFIG_IDF_TARGET_ESP32P4
#include "driver/jpeg_decode.h"
#include "driver/ppa.h"
#include "esp_h264_dec.h"
#include "esp_h264_dec_param.h"
#include "esp_h264_dec_sw.h"
#include "esp_h264_types.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_hs_mbuf.h"
#include "os/os_mbuf.h"

#include "ble_link_boost.h"
#include "nav_map.h"
#include "nav_route.h"
#include "nav_screen.h"
#include "nav_tiles.h"
#include "nav_tile_store.h"
#include "ui_mode.h"

static const char *TAG = "ble_nav";

/* ---- wire protocol constants (mirror Dart) ---- */
#define NAV_OP_BEGIN   0x01
#define NAV_OP_END     0x02
#define NAV_OP_STOP    0x03
#define NAV_OP_HELLO   0x04
#define NAV_OP_TILE_BEGIN 0x05
#define NAV_OP_TILE_END   0x06
#define NAV_OP_VIEW       0x07
#define NAV_OP_ROUTE_BEGIN 0x08
#define NAV_OP_ROUTE_END   0x09
#define NAV_OP_GUIDE       0x0A
#define NAV_OP_FOUND_BEGIN 0x0B
#define NAV_OP_FOUND_END   0x0C
#define NAV_OP_PATCH_BEGIN 0x0D
#define NAV_OP_PATCH_END   0x0E
#define NAV_OP_H264_BEGIN  0x0F
#define NAV_OP_H264_END    0x10
#define NAV_OP_CAMERA      0x11
#define NAV_OP_PHONE_BATT  0x12

#define NAV_ST_STATE   0x10
#define NAV_ST_ACK     0x11
#define NAV_ST_TILE_ACK 0x12
#define NAV_ST_DEST     0x13
#define NAV_ST_DROPPED  0x14
#define NAV_ST_ZOOM     0x15
#define NAV_ST_LOOK     0x18
#define NAV_ST_SOURCE   0x19
#define NAV_ST_SEARCH   0x16
#define NAV_ST_EMPTY    0x17
#define NAV_ST_HEADING  0x1A
#define NAV_ST_PAN      0x1B

#define NAV_BEGIN_LEN  (1 + 2 + 2 + 4 + 2)
#define NAV_END_LEN    (1 + 2)
#define NAV_TILE_BEGIN_LEN (1 + 1 + 1 + 4 + 4 + 4 + 2)
#define NAV_VIEW_LEN       (1 + 4 + 4 + 1 + 2)
#define NAV_VIEW_LEN_SPEED (NAV_VIEW_LEN + 2)
#define NAV_ROUTE_BEGIN_LEN (1 + 2 + 2)
#define NAV_FOUND_BEGIN_LEN (1 + 1 + 2 + 2)
#define NAV_GUIDE_LEN       (1 + 1 + 2 + 4 + 2 + 1)
#define NAV_PATCH_BEGIN_LEN (1 + 2 + 2 + 2 + 2 + 4 + 2)

#define NAV_CANVAS_W 400
#define NAV_CANVAS_H 240

/* How often the map is redrawn between the phone's position updates. The
 * phone speaks twice a second, which as a step is plainly visible; the head
 * unit knows the speed and heading, so in between it carries the view
 * forward itself and redraws. Aim for a frame every 60 ms; buffer backpressure
 * automatically limits this when composing or displaying takes longer. */
#define NAV_FRAME_MS 60
/* How often the view is carried forward between the phone's position
 * messages. Those arrive twice a second, which is a visible hop if the map
 * only moves when one lands; in between, the rider's own speed and heading
 * say where they have got to. Match the render cadence. */
#define NAV_STEP_MS 60
/* How soon to come back for a render the buffer was too busy to take. The
 * screen swaps on a 25 ms tick and holds the buffer one tick after that, so
 * anything under that is a wasted wake-up and much over it is a visible
 * stall. */
#define NAV_RENDER_RETRY_MS 25

/* With no frame for this long the link goes back to its normal duty cycle.
 * Not a fault and not shown on screen: the app skips frames whose pixels did
 * not change, so a parked bike is silent by design. */
#define NAV_IDLE_US (6 * 1000 * 1000)

typedef enum { ST_IDLE, ST_RECEIVING, ST_DECODING } nav_state_t;

/* What the open transfer is carrying. One at a time: the app waits for the
 * acknowledgement before it starts the next. */
typedef enum { RX_FRAME, RX_PATCH, RX_H264, RX_TILE, RX_ROUTE, RX_FOUND } rx_kind_t;

typedef enum { EV_FRAME, EV_PATCH, EV_H264, EV_TILE, EV_VIEW, EV_CAMERA, EV_STATE, EV_STOP, EV_REJECT,
               EV_DEST, EV_ROUTE, EV_ZOOM, EV_LOOK, EV_SEARCH,
               EV_FOUND, EV_REDRAW, EV_RESTYLE, EV_PAN } ev_kind_t;
typedef struct {
    ev_kind_t kind;
    uint16_t  seq;
    uint8_t   reason;   /* EV_REJECT */
    int32_t   lat_e7;   /* EV_DEST */
    int32_t   lon_e7;
    uint8_t   zoom;     /* EV_ZOOM */
    int8_t    zoom_dir; /* EV_ZOOM: +1 in, -1 out */
    uint8_t   heading;  /* EV_REDRAW: 1 auto/heading-up, 0 north-up */
    int16_t   dx, dy;   /* EV_PAN */
    int64_t   at_us;    /* EV_STOP: ignore a stop older than a resumed VIEW */
    bool      following; /* EV_LOOK: back on the rider, ignore lat/lon */
    char      query[NAV_SEARCH_QUERY];   /* EV_SEARCH */
} nav_evt_t;

static QueueHandle_t s_q;
static TaskHandle_t  s_task;

static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_ctrl_handle;

/* Receive state. Written by the host task, read by the worker only after an
 * EV_TILE (or EV_ROUTE, EV_FOUND) hands it over — the queue carries the
 * barrier — and never written again until the worker has replied: the app
 * sends one thing at a time. */
static volatile nav_state_t s_state = ST_IDLE;
static uint8_t  *s_stage;
static uint32_t  s_expect;
static uint32_t  s_got;
static uint16_t  s_seq;
static rx_kind_t s_rx_kind;
static bool s_route_typed;
static uint8_t   s_tile_z, s_tile_fmt;
static uint32_t  s_tile_x, s_tile_y;
static uint16_t  s_frame_w, s_frame_h;
static uint16_t  s_patch_x, s_patch_y, s_patch_w, s_patch_h;

/* Worker task only. */
#if CONFIG_IDF_TARGET_ESP32P4
static jpeg_decoder_handle_t s_jpgd;
static ppa_client_handle_t   s_ppa;
static esp_h264_dec_handle_t s_h264;
static esp_h264_dec_param_handle_t s_h264_param;
static uint8_t *s_dec;             /* RGB565 at the frame/patch's own size */
static size_t   s_dec_bytes;
static uint16_t s_dec_w, s_dec_h;
static uint16_t *s_canvas;         /* persistent 400x240 RGB565 canvas for 3x3 patches + shift */
static size_t   s_canvas_bytes;
static bool     s_canvas_valid;
#endif
static bool     s_picture_mode;    /* phone is streaming JPEG map pictures */
static size_t   s_cache_line = 64;
static bool     s_boosted;
static int64_t  s_last_frame_us;
static int64_t  s_last_view_us;   /* last position from the phone */
static int64_t  s_last_step_us;   /* last dead-reckoning step */

/* The host only publishes one latest observation. Map state belongs to the
 * worker: a packet must not replace the centre halfway through composition. */
static portMUX_TYPE s_view_mux = portMUX_INITIALIZER_UNLOCKED;
static struct {
    int32_t lat, lon;
    uint8_t zoom;
    uint16_t heading, speed;
    int64_t at_us;
    bool pending;
} s_latest_view;

static ble_nav_stats_t s_stats;

/* ---- helpers ---- */

static void notify(uint8_t status, uint8_t a, uint16_t b, uint16_t c)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || s_ctrl_handle == 0) {
        /* No link or no CTRL handle means the app hears nothing back and waits
         * on its own timeout — worth a line, because from the phone side it is
         * indistinguishable from a head unit that ignores the protocol. */
        ESP_LOGW(TAG, "notify 0x%02x dropped: conn=%u ctrl_handle=%u",
                 status, (unsigned)s_conn, (unsigned)s_ctrl_handle);
        return;
    }
    uint8_t f[6] = { status, a, (uint8_t)b, (uint8_t)(b >> 8),
                     (uint8_t)c, (uint8_t)(c >> 8) };
    /* Ride out a congested host: an acknowledgement lands right after sixty
     * chunk writes, which is exactly when NimBLE's mbuf pool is emptiest. A
     * dropped one is not cosmetic — the phone waits, times out and sends the
     * whole tile again (seen on the bench as tiles decoded twice). The pool
     * drains in milliseconds, so a bounded retry is enough. */
    for (int attempt = 0; attempt < 200; attempt++) {
        struct os_mbuf *om = ble_hs_mbuf_from_flat(f, sizeof(f));
        if (om && ble_gatts_notify_custom(s_conn, s_ctrl_handle, om) == 0) return;
        if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGW(TAG, "notify status=0x%02x gave up", status);
}

/* Somewhere to go, picked on the panel. Nine bytes rather than the usual six
 * — the phone tells the two apart by the status byte. */
static void notify_dest(int32_t lat_e7, int32_t lon_e7)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || s_ctrl_handle == 0) return;
    uint8_t f[9] = { NAV_ST_DEST };
    memcpy(&f[1], &lat_e7, 4);
    memcpy(&f[5], &lon_e7, 4);
    for (int attempt = 0; attempt < 200; attempt++) {
        struct os_mbuf *om = ble_hs_mbuf_from_flat(f, sizeof(f));
        if (om && ble_gatts_notify_custom(s_conn, s_ctrl_handle, om) == 0) return;
        if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGW(TAG, "destination notify gave up");
}

/* Where the head unit is looking, after the rider dragged the map. Ten bytes:
 * the follow flag first, because "back on the rider" carries no position
 * worth reading. The phone fetches tiles around this instead of around the
 * rider — without it a dragged view runs out of ground at the edge of what
 * was already sent. */
static void notify_look(bool following, int32_t lat_e7, int32_t lon_e7)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || s_ctrl_handle == 0) return;
    uint8_t f[10] = { NAV_ST_LOOK, (uint8_t)(following ? 0 : 1) };
    memcpy(&f[2], &lat_e7, 4);
    memcpy(&f[6], &lon_e7, 4);
    for (int attempt = 0; attempt < 200; attempt++) {
        struct os_mbuf *om = ble_hs_mbuf_from_flat(f, sizeof(f));
        if (om && ble_gatts_notify_custom(s_conn, s_ctrl_handle, om) == 0) return;
        if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGW(TAG, "look notify gave up");
}

/* What the rider typed. Longer than the usual six bytes and the only
 * head-to-phone message that carries text: [status][len][UTF-8]. */
static void notify_search(const char *q)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || s_ctrl_handle == 0 || !q) return;
    size_t n = strlen(q);
    if (n == 0) return;
    if (n > NAV_SEARCH_QUERY - 1) n = NAV_SEARCH_QUERY - 1;
    uint8_t f[2 + NAV_SEARCH_QUERY];
    f[0] = NAV_ST_SEARCH;
    f[1] = (uint8_t)n;
    memcpy(&f[2], q, n);
    for (int attempt = 0; attempt < 100; attempt++) {
        struct os_mbuf *om = ble_hs_mbuf_from_flat(f, 2 + n);
        if (om && ble_gatts_notify_custom(s_conn, s_ctrl_handle, om) == 0) return;
        if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGW(TAG, "search notify gave up");
}

/* A tile we had to drop. Same worker task as everything else here, so the
 * notify can go out directly. */
static void on_tile_evicted(uint8_t z, uint32_t x, uint32_t y)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || s_ctrl_handle == 0) return;
    uint8_t f[10] = { NAV_ST_DROPPED, z };
    memcpy(&f[2], &x, 4);
    memcpy(&f[6], &y, 4);
    for (int attempt = 0; attempt < 100; attempt++) {
        struct os_mbuf *om = ble_hs_mbuf_from_flat(f, sizeof(f));
        if (om && ble_gatts_notify_custom(s_conn, s_ctrl_handle, om) == 0) return;
        if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* From the LVGL task, so it only enqueues — the notify happens on the worker
 * like every other one. */
static void on_dest_picked(int32_t lat_e7, int32_t lon_e7)
{
    if (!s_q) return;
    nav_evt_t ev = { .kind = EV_DEST, .lat_e7 = lat_e7, .lon_e7 = lon_e7 };
    xQueueSend(s_q, &ev, 0);
    /* Sign printed on its own: "-0.5" has an integer part of zero, and
     * printing that part as a number loses the minus entirely. */
    ESP_LOGI(TAG, "destination picked on the panel: %s%ld.%07ld, %s%ld.%07ld",
             lat_e7 < 0 ? "-" : "", (long)labs(lat_e7) / 10000000,
             (long)labs(lat_e7) % 10000000,
             lon_e7 < 0 ? "-" : "", (long)labs(lon_e7) / 10000000,
             (long)labs(lon_e7) % 10000000);
}

/* The rider dragged the map, or asked to go back to following themselves.
 * From the LVGL task, so it only queues; the worker does the notify and the
 * redraw. */
static void on_look_changed(bool following, int32_t lat_e7, int32_t lon_e7)
{
    if (!s_q) return;
    nav_evt_t ev = { .kind = EV_LOOK, .following = following,
                     .lat_e7 = lat_e7, .lon_e7 = lon_e7 };
    xQueueSend(s_q, &ev, 0);
}

/* The rider pressed a zoom button. The map changes level at once — it has
 * layers either side to fall back on — and the phone is asked for tiles at
 * the new level, since only it can fetch them. From the LVGL task, so the
 * notify goes through the worker like every other one. */
static void on_zoom_picked(uint8_t zoom, int8_t delta)
{
    nav_map_set_zoom(zoom);
    if (!s_q) return;
    nav_evt_t ev = { .kind = EV_ZOOM, .zoom = zoom, .zoom_dir = delta };
    xQueueSend(s_q, &ev, 0);
    ESP_LOGI(TAG, "zoom %u (dir=%d) chosen on the panel", (unsigned)zoom, (int)delta);
}

static void on_pan(int16_t dx, int16_t dy)
{
    if (!s_q) return;
    nav_evt_t ev = { .kind = EV_PAN, .dx = dx, .dy = dy };
    xQueueSend(s_q, &ev, 0);
}

/* The rotate button on the panel. It has already changed the camera (the
 * override is atomic); this also forwards the mode to the phone. */
static void on_heading_changed(int degrees)
{
    nav_map_set_heading_override(degrees);
    if (!s_q) return;
    nav_evt_t ev = { .kind = EV_REDRAW, .heading = (degrees < 0) ? 1 : 0 };
    xQueueSend(s_q, &ev, 0);
    ESP_LOGI(TAG, "camera %s", degrees < 0 ? "heading-up" : "north-up");
}

/* Coalesce rapid taps. A full queue already wakes the worker. */
static atomic_bool s_restyle_pending;
static void on_restyle_changed(void)
{
    if (!s_q || atomic_exchange(&s_restyle_pending, true)) return;
    nav_evt_t ev = { .kind = EV_RESTYLE };
    xQueueSend(s_q, &ev, 0);
}

/* From the LVGL task when the rider has typed enough to look for. */
static void on_search_typed(const char *q)
{
    if (!s_q || !q) return;
    nav_evt_t ev = { .kind = EV_SEARCH };
    strncpy(ev.query, q, sizeof(ev.query) - 1);
    xQueueSend(s_q, &ev, 0);
}

/* Tell every subscribed link, not only the one that owns the bridge.
 *
 * Acknowledgements belong to whoever sent the thing being acknowledged, but
 * whether this screen is live is a fact about the panel and everybody's
 * business. Sending it only to the bridge owner deadlocked the bench: a
 * second phone took the binding while the navigator phone was quiet over a
 * mode switch, so the navigator never heard that the screen was live again —
 * and since it only writes when it believes the screen is live, it never
 * wrote again, and never took the binding back. */
static void notify_all(uint8_t status, uint8_t a, uint16_t b, uint16_t c)
{
    if (s_ctrl_handle == 0) return;
    const uint8_t f[6] = { status, a, (uint8_t)b, (uint8_t)(b >> 8),
                           (uint8_t)c, (uint8_t)(c >> 8) };
    for (uint16_t h = 0; h < 8; h++) {
        struct ble_gap_conn_desc d;
        if (ble_gap_conn_find(h, &d) != 0) continue;
        if (d.role != BLE_GAP_ROLE_SLAVE) continue;
        for (int attempt = 0; attempt < 20; attempt++) {
            struct os_mbuf *om = ble_hs_mbuf_from_flat(f, sizeof(f));
            /* A link that never subscribed simply refuses; that is fine. */
            if (om && ble_gatts_notify_custom(h, s_ctrl_handle, om) == 0) break;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

static void notify_state(void)
{
    const bool live = (ui_mode_get() == UI_MODE_NAV);
    const bool vector = nav_tile_store_vector_ready();
    /* Bit 1 of the mode byte says the ground is on the card. Old apps read
     * the byte as a boolean and see the same "navigator is live" they always
     * did; a new app stops sending PNGs. */
    notify_all(NAV_ST_STATE, (uint8_t)((live ? 1 : 0) | (vector ? 2 : 0) | 4),
               live ? 1 : 0, BLE_NAV_MAX_DATA);

    /* And say so when the store is empty. The phone never sends the same tile
     * twice, so after a reboot it has to be told that what it sent is gone -
     * otherwise the panel sits on a bare map while the position keeps
     * arriving, which is exactly what the bench showed: 248 position updates
     * and `tiles ok=0`. Eviction notices cover losing tiles one at a time;
     * this covers losing all of them at once. */
    nav_tiles_stats_t ts;
    nav_tiles_get_stats(&ts);
    uint8_t zmin = 0, zmax = 0;
    if (vector) nav_tile_store_vector_zooms(&zmin, &zmax);
    /* Tell the phone where the ground is coming from. A vector package means
     * it can stop forwarding PNGs altogether and send only VIEW/ROUTE/GUIDE
     * — the whole point of the offline package. */
    notify_all(NAV_ST_SOURCE, vector ? 1 : 0, zmin, zmax);
    if (ts.stored == 0 && !vector) notify_all(NAV_ST_EMPTY, 0, 0, 0);
}

static void set_boost(bool on)
{
    if (on == s_boosted) return;
    s_boosted = on;
    /* Unlike the firmware update, do NOT park the sensor arbiter: frames flow
     * for the whole ride, and a cadence or speed sensor waking up mid-ride
     * still has to be able to connect. */
    ble_link_boost_request(s_conn, on, false);
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Compose the current view from the tiles we hold and put it on screen.
 * Cheap — a screenful is 768 KB of memcpy — so it runs on every position
 * update and again whenever a tile that might be visible arrives. */
/* Set when a render had to be skipped because the buffer was busy, cleared
 * when that render finally happens. Without it a skipped render was simply
 * lost: the tile that prompted it sat in the store, decoded and ready, while
 * its square on the screen stayed blank until something else happened to ask
 * for a redraw. Panning made that constant — tiles arrive faster than the
 * buffer frees, so most of them were composed by nobody. */
static atomic_bool s_render_owed;

static void render_view(void)
{
    if (s_picture_mode) return;
    uint16_t *dst = nav_screen_back_buffer();
    if (!dst) {                  /* the last one is still on its way out */
        atomic_store(&s_render_owed, true);
        return;
    }
    atomic_store(&s_render_owed, false);
    if (ui_mode_get() != UI_MODE_NAV) return;
    const int64_t t0 = esp_timer_get_time();
    int wanted = 0;
    const int have = nav_map_render(dst, nav_screen_width(),
                                    nav_screen_height(), &wanted);
    nav_screen_set_map_coverage(have, wanted);
    const int64_t t1 = esp_timer_get_time();
    /* Push the frame out of the cache before LVGL's DMA reads it. Timed
     * separately because it is 768 KB of write-back and therefore a fixed
     * cost per frame, unlike composing, which depends on what is missing. */
    esp_cache_msync(dst, nav_screen_back_buffer_bytes(),
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    const int64_t t2 = esp_timer_get_time();
    nav_screen_commit();
    s_stats.renders++;
    s_stats.render_last_ms = (uint32_t)((t2 - t0) / 1000);
    s_stats.compose_us = (uint32_t)(t1 - t0);
    s_stats.msync_us = (uint32_t)(t2 - t1);
    s_stats.last_have = have;
    s_stats.last_wanted = wanted;
    /* How many names the frame placed. nav_map_render publishes them on the
     * way out; copying the small list here is cheaper than plumbing a count
     * through the compositor's code. */
    nav_map_label_t labels[NAV_MAP_LABELS_MAX];
    s_stats.last_labels = nav_map_copy_labels(labels, NAV_MAP_LABELS_MAX);
    s_last_frame_us = esp_timer_get_time();
}

static void apply_latest_view(void)
{
    portENTER_CRITICAL(&s_view_mux);
    const int32_t lat = s_latest_view.lat, lon = s_latest_view.lon;
    const uint8_t zoom = s_latest_view.zoom;
    const uint16_t heading = s_latest_view.heading, speed = s_latest_view.speed;
    const int64_t at_us = s_latest_view.at_us;
    const bool pending = s_latest_view.pending;
    s_latest_view.pending = false;
    portEXIT_CRITICAL(&s_view_mux);
    if (!pending) return;
    nav_map_set_view(lat, lon, zoom, heading);
    nav_map_set_speed(speed);
    nav_screen_position_received();
    s_stats.views++;
    s_stats.streaming = true;
    s_last_view_us = at_us;
    nav_screen_set_streaming(true);
    set_boost(true);
}

/* Carry the view forward and redraw, so the map glides instead of stepping
 * twice a second.
 *
 * This used to live in the queue-timeout branch, which meant it only ran when
 * nothing else was happening — and while tiles stream in, something always
 * is. The map then sat still between position messages and jumped when one
 * arrived, which is exactly when a rider is looking at it. Now it runs on
 * every pass and gates on the clock instead.
 *
 * Only while the phone is actually feeding us: otherwise we would drift off
 * on a stale speed. Dragged away from the rider nothing moves anyway. */
static void step_view(void)
{
    if (s_picture_mode) return;
    const int64_t now = esp_timer_get_time();
    if (!s_stats.streaming || s_last_view_us == 0 ||
        now - s_last_view_us >= 1500 * 1000) {
        s_last_step_us = now;
        return;
    }
    if (now - s_last_step_us < NAV_STEP_MS * 1000) return;
    const int64_t elapsed_ms = (now - s_last_step_us) / 1000;
    /* A resumed link must not travel the whole time it was disconnected. */
    const uint32_t dt = elapsed_ms > 250 ? 250 : (uint32_t)elapsed_ms;
    s_last_step_us = now;
    nav_map_dead_reckon(dt);
    /* Tile/route arrivals force their own redraw. A stationary pose does not
     * need another full-screen bitmap just because the frame clock fired. */
    if (nav_map_pose_changed()) render_view();
}

/* How many tiles one idle pass may lift off the microSD card.
 *
 * A read plus a decode is tens of milliseconds and this runs on the worker
 * that also answers the phone, so it is done a couple at a time between
 * events rather than as one long stall with a frozen map. A screenful comes
 * up over about a second — a different world from the same tiles over BLE,
 * where one of them takes that long on its own. */
#define NAV_SD_PREFETCH_PER_PASS 2

/* Fill the holes in the view from the card, when there is one.
 *
 * Only what the view actually covers, and only what is not already in a slot.
 * Tiles the card does not have cost one failed open each and are then
 * remembered as missing (nav_tile_store.c), so riding over ground the card
 * does not cover does not turn into a stream of filesystem calls. */
static void prefetch_pass(void)
{
    if (ui_mode_get() != UI_MODE_NAV) return;
    if (!nav_tile_store_ready()) return;

    uint8_t z;
    int64_t x0, x1, y0, y1;
    if (!nav_map_view_tiles(&z, &x0, &x1, &y0, &y1)) return;

    /* Widest layer first, sharpest last - the opposite of the order the
     * picture is composed in, and on purpose. One tile six levels down covers
     * sixty-four by sixty-four of the detail, so a single read puts a whole
     * blurred map on the screen; the detail then sharpens it over the next
     * few passes. Fetching detail first would leave the rider looking at bare
     * ground with two sharp squares in it.
     *
     * An NVT1 package usually starts higher than z-6 (the demo one starts at
     * z11). Asking for a level outside it is a failed open per tile per
     * pass, so clamp the fallback sweep to what vector.idx advertises. */
    static const int k_dz[] = { NAV_WIDE_DZ, NAV_COARSE_DZ, 0 };
    const bool vector = nav_tile_store_vector_ready();
    uint8_t vzmin = 0, vzmax = 0;
    if (vector) nav_tile_store_vector_zooms(&vzmin, &vzmax);
    int budget = NAV_SD_PREFETCH_PER_PASS;
    bool got = false;
    for (unsigned i = 0; i < sizeof k_dz / sizeof k_dz[0] && budget > 0; i++) {
        const int dz = k_dz[i];
        if (dz > z) continue;
        const uint8_t lz = (uint8_t)(z - dz);
        if (vector && (lz < vzmin || lz > vzmax)) continue;
        for (int64_t ty = y0 >> dz; ty <= (y1 >> dz) && budget > 0; ty++) {
            for (int64_t tx = x0 >> dz; tx <= (x1 >> dz) && budget > 0; tx++) {
                if (tx < 0 || ty < 0) continue;
                if (nav_tiles_have(lz, (uint32_t)tx, (uint32_t)ty)) continue;
                if (!nav_tiles_load_cached(lz, (uint32_t)tx, (uint32_t)ty)) continue;
                budget--;
                got = true;
            }
        }
    }
    if (got) {
        nav_screen_set_activity("Loading SD map");
        render_view();
    }
}

static void handle_tile(const nav_evt_t *ev)
{
    const int64_t t0 = esp_timer_get_time();
    uint8_t ack;
    if (s_got != s_expect) {
        ack = NAV_ACK_TRUNCATED;
    } else if (nav_tiles_put(s_tile_z, s_tile_x, s_tile_y, s_tile_fmt,
                             s_stage, s_got)) {
        ack = NAV_ACK_OK;
    } else {
        ack = NAV_ACK_DECODE;
    }
    const uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    s_state = ST_IDLE;

    s_stats.tile_last_bytes = s_got;
    s_stats.tile_last_ms = ms;
    if (ack == NAV_ACK_OK) {
        s_stats.tiles_ok++;
        /* A tile that just landed may be one the screen is waiting for. */
        render_view();
    } else {
        s_stats.tiles_failed++;
        nav_screen_set_activity("Map error");
    }
    notify(NAV_ST_TILE_ACK, ack, ev->seq, (uint16_t)(ms > 0xFFFF ? 0xFFFF : ms));
}

static void handle_route(const nav_evt_t *ev)
{
    uint8_t ack;
    if (s_got != s_expect) {
        ack = NAV_ACK_TRUNCATED;
    } else {
        ack = nav_route_set(s_stage, s_got, s_route_typed) ? NAV_ACK_OK : NAV_ACK_BAD_PARAM;
    }
    s_state = ST_IDLE;
    if (ack == NAV_ACK_OK) render_view();
    notify(NAV_ST_TILE_ACK, ack, ev->seq, 0);
}

/* Results for a typed query: count x [i32 lat_e7][i32 lon_e7][u8 len][name].
 * Parsed here rather than in nav_screen so the UI never sees a wire format. */
static void handle_found(const nav_evt_t *ev)
{
    uint8_t ack = NAV_ACK_OK;
    nav_search_hit_t hits[NAV_SEARCH_MAX];
    size_t n = 0;
    if (s_got != s_expect) {
        ack = NAV_ACK_TRUNCATED;
    } else {
        size_t off = 0;
        while (off + 9 <= s_got && n < NAV_SEARCH_MAX) {
            int32_t lat_e7, lon_e7;
            memcpy(&lat_e7, s_stage + off, 4);
            memcpy(&lon_e7, s_stage + off + 4, 4);
            const uint8_t nl = s_stage[off + 8];
            off += 9;
            if (off + nl > s_got) { ack = NAV_ACK_BAD_PARAM; break; }
            size_t copy = nl < NAV_SEARCH_NAME - 1 ? nl : NAV_SEARCH_NAME - 1;
            memcpy(hits[n].name, s_stage + off, copy);
            hits[n].name[copy] = '\0';
            hits[n].lat_e7 = lat_e7;
            hits[n].lon_e7 = lon_e7;
            n++;
            off += nl;
        }
    }
    s_state = ST_IDLE;
    if (ack == NAV_ACK_OK) {
        nav_screen_set_results(hits, n);
        ESP_LOGI(TAG, "search: %u result(s)", (unsigned)n);
    }
    notify(NAV_ST_ACK, ack, ev->seq, 0);
}

#if CONFIG_IDF_TARGET_ESP32P4
static size_t align_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

static bool ensure_decode_buffer(uint16_t w, uint16_t h)
{
    if (s_dec && s_dec_w == w && s_dec_h == h) return true;
    if (s_dec) { heap_caps_free(s_dec); s_dec = NULL; }
    size_t need = (size_t)align_up(w, 16) * align_up(h, 16) * 2;
    s_dec_bytes = align_up(need, s_cache_line);
    s_dec = heap_caps_aligned_calloc(s_cache_line, 1, s_dec_bytes,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (!s_dec) {
        s_dec_bytes = 0;
        s_dec_w = s_dec_h = 0;
        ESP_LOGE(TAG, "no PSRAM for a %ux%u decode buffer", w, h);
        return false;
    }
    s_dec_w = w;
    s_dec_h = h;
    return true;
}

static bool decode_frame_into(uint8_t *dst, size_t dst_bytes, uint32_t len)
{
    jpeg_decode_cfg_t cfg = {
        .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
        .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
    };
    uint32_t out_size = 0;
    esp_err_t r = jpeg_decoder_process(s_jpgd, &cfg, s_stage, len,
                                       dst, dst_bytes, &out_size);
    if (r != ESP_OK) {
        ESP_LOGW(TAG, "jpeg decode failed: %s", esp_err_to_name(r));
        return false;
    }
    return true;
}

static bool scale_frame_into(uint16_t *dst, size_t dst_bytes, uint16_t w, uint16_t h)
{
    const int pw = nav_screen_width();
    const int ph = nav_screen_height();
    esp_cache_msync(s_dec, s_dec_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    ppa_srm_oper_config_t op = {
        .in = {
            .buffer  = s_dec,
            .pic_w   = align_up(w, 16),
            .pic_h   = align_up(h, 16),
            .block_w = w,
            .block_h = h,
            .srm_cm  = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer      = dst,
            .buffer_size = dst_bytes,
            .pic_w       = (uint32_t)pw,
            .pic_h       = (uint32_t)ph,
            .srm_cm      = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = (float)pw / (float)w,
        .scale_y = (float)ph / (float)h,
        .mode    = PPA_TRANS_MODE_BLOCKING,
    };
    esp_err_t e = ppa_do_scale_rotate_mirror(s_ppa, &op);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "ppa scale %ux%u -> %dx%d: %s", w, h, pw, ph, esp_err_to_name(e));
        return false;
    }
    return true;
}

static uint8_t present_frame(uint16_t w, uint16_t h, uint32_t len)
{
    if (ui_mode_get() != UI_MODE_NAV) return NAV_ACK_HIDDEN;
    uint16_t *dst = nav_screen_back_buffer();
    if (!dst) return NAV_ACK_BUSY;
    const size_t dst_bytes = nav_screen_back_buffer_bytes();
    const int pw = nav_screen_width();
    const int ph = nav_screen_height();

    if (w == pw && h == ph) {
        if (!decode_frame_into((uint8_t *)dst, dst_bytes, len)) return NAV_ACK_DECODE;
    } else {
        if (!ensure_decode_buffer(w, h)) return NAV_ACK_DECODE;
        if (!decode_frame_into(s_dec, s_dec_bytes, len)) return NAV_ACK_DECODE;
        if (!scale_frame_into(dst, dst_bytes, w, h)) return NAV_ACK_DECODE;
    }
    esp_cache_msync(dst, dst_bytes,
                    ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    nav_screen_commit();
    return NAV_ACK_OK;
}

static void handle_frame(const nav_evt_t *ev)
{
    const int64_t t0 = esp_timer_get_time();
    const uint16_t w = s_frame_w, h = s_frame_h;
    const uint32_t len = s_got;

    uint8_t ack;
    if (!s_jpgd || !s_ppa) {
        ack = NAV_ACK_DECODE;
    } else if (s_got != s_expect) {
        ack = NAV_ACK_TRUNCATED;
    } else {
        ack = present_frame(w, h, len);
    }

    const uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    s_state = ST_IDLE;

    if (ack == NAV_ACK_OK) {
        s_picture_mode = true;
        s_last_frame_us = esp_timer_get_time();
        nav_screen_set_streaming(true);
        nav_screen_set_activity(NULL);
    } else {
        ESP_LOGD(TAG, "frame #%u %ux%u %u B rejected (%u)", ev->seq, w, h,
                 (unsigned)len, ack);
    }
    notify(NAV_ST_ACK, ack, ev->seq, (uint16_t)(ms > 0xFFFF ? 0xFFFF : ms));
}

static bool ensure_canvas(void)
{
    if (s_canvas) return true;
    size_t need = (size_t)NAV_CANVAS_W * NAV_CANVAS_H * 2;
    s_canvas_bytes = align_up(need, s_cache_line);
    s_canvas = heap_caps_aligned_calloc(s_cache_line, 1, s_canvas_bytes,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (!s_canvas) {
        s_canvas_bytes = 0;
        ESP_LOGE(TAG, "no PSRAM for %dx%d nav canvas", NAV_CANVAS_W, NAV_CANVAS_H);
        return false;
    }
    return true;
}

static uint8_t present_canvas(void)
{
    if (ui_mode_get() != UI_MODE_NAV) return NAV_ACK_HIDDEN;
    uint16_t *dst = nav_screen_back_buffer();
    if (!dst) return NAV_ACK_BUSY;
    const size_t dst_bytes = nav_screen_back_buffer_bytes();
    const int pw = nav_screen_width();
    const int ph = nav_screen_height();

    esp_cache_msync(s_canvas, s_canvas_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    ppa_srm_oper_config_t op = {
        .in = {
            .buffer  = s_canvas,
            .pic_w   = NAV_CANVAS_W,
            .pic_h   = NAV_CANVAS_H,
            .block_w = NAV_CANVAS_W,
            .block_h = NAV_CANVAS_H,
            .srm_cm  = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer      = dst,
            .buffer_size = dst_bytes,
            .pic_w       = (uint32_t)pw,
            .pic_h       = (uint32_t)ph,
            .srm_cm      = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = (float)pw / (float)NAV_CANVAS_W,
        .scale_y = (float)ph / (float)NAV_CANVAS_H,
        .mode    = PPA_TRANS_MODE_BLOCKING,
    };
    if (ppa_do_scale_rotate_mirror(s_ppa, &op) != ESP_OK) {
        return NAV_ACK_DECODE;
    }
    esp_cache_msync(dst, dst_bytes,
                    ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    nav_screen_commit();
    return NAV_ACK_OK;
}

static void shift_canvas(int16_t panel_dx, int16_t panel_dy)
{
    if (!s_canvas_valid || !s_canvas || !s_ppa) return;
    /* 400x240 is exact 1/2 of the 800x480 panel. */
    const int dx = panel_dx / 2;
    const int dy = panel_dy / 2;
    if (dx == 0 && dy == 0) return;

    const uint16_t bg = 0xE71C; /* neutral light map gray in RGB565 */
    if (dy >= 0) {
        for (int y = NAV_CANVAS_H - 1; y >= 0; y--) {
            uint16_t *dst_row = s_canvas + y * NAV_CANVAS_W;
            const int sy = y - dy;
            if (sy < 0 || sy >= NAV_CANVAS_H) {
                for (int x = 0; x < NAV_CANVAS_W; x++) dst_row[x] = bg;
                continue;
            }
            const uint16_t *src_row = s_canvas + sy * NAV_CANVAS_W;
            if (dx >= 0) {
                const int copy_w = NAV_CANVAS_W - dx;
                if (copy_w > 0) memmove(dst_row + dx, src_row, (size_t)copy_w * 2);
                const int fill_w = dx < NAV_CANVAS_W ? dx : NAV_CANVAS_W;
                for (int x = 0; x < fill_w; x++) dst_row[x] = bg;
            } else {
                const int sdx = -dx;
                const int copy_w = NAV_CANVAS_W - sdx;
                if (copy_w > 0) memmove(dst_row, src_row + sdx, (size_t)copy_w * 2);
                const int start_x = copy_w > 0 ? copy_w : 0;
                for (int x = start_x; x < NAV_CANVAS_W; x++) dst_row[x] = bg;
            }
        }
    } else {
        for (int y = 0; y < NAV_CANVAS_H; y++) {
            uint16_t *dst_row = s_canvas + y * NAV_CANVAS_W;
            const int sy = y - dy;
            if (sy < 0 || sy >= NAV_CANVAS_H) {
                for (int x = 0; x < NAV_CANVAS_W; x++) dst_row[x] = bg;
                continue;
            }
            const uint16_t *src_row = s_canvas + sy * NAV_CANVAS_W;
            if (dx >= 0) {
                const int copy_w = NAV_CANVAS_W - dx;
                if (copy_w > 0) memmove(dst_row + dx, src_row, (size_t)copy_w * 2);
                const int fill_w = dx < NAV_CANVAS_W ? dx : NAV_CANVAS_W;
                for (int x = 0; x < fill_w; x++) dst_row[x] = bg;
            } else {
                const int sdx = -dx;
                const int copy_w = NAV_CANVAS_W - sdx;
                if (copy_w > 0) memmove(dst_row, src_row + sdx, (size_t)copy_w * 2);
                const int start_x = copy_w > 0 ? copy_w : 0;
                for (int x = start_x; x < NAV_CANVAS_W; x++) dst_row[x] = bg;
            }
        }
    }
    present_canvas();
}

static void handle_patch(const nav_evt_t *ev)
{
    const int64_t t0 = esp_timer_get_time();
    const uint16_t x = s_patch_x, y = s_patch_y, w = s_patch_w, h = s_patch_h;
    const uint32_t len = s_got;

    uint8_t ack;
    if (!s_jpgd || !s_ppa) {
        ack = NAV_ACK_DECODE;
    } else if (s_got != s_expect) {
        ack = NAV_ACK_TRUNCATED;
    } else if (!ensure_canvas() || !ensure_decode_buffer(w, h) ||
               !decode_frame_into(s_dec, s_dec_bytes, len)) {
        ack = NAV_ACK_DECODE;
    } else {
        esp_cache_msync(s_dec, s_dec_bytes,
                        ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
        const uint16_t *src = (const uint16_t *)s_dec;
        const size_t stride = align_up(w, 16);
        for (uint16_t row = 0; row < h; row++) {
            memcpy(s_canvas + (size_t)(y + row) * NAV_CANVAS_W + x,
                   src + (size_t)row * stride,
                   (size_t)w * 2);
        }
        s_canvas_valid = true;
        ack = present_canvas();
    }

    const uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    s_state = ST_IDLE;

    if (ack == NAV_ACK_OK) {
        s_picture_mode = true;
        s_last_frame_us = esp_timer_get_time();
        nav_screen_set_streaming(true);
        nav_screen_set_activity(NULL);
    } else {
        ESP_LOGD(TAG, "patch #%u (%u,%u %ux%u) %u B rejected (%u)",
                 ev->seq, x, y, w, h, (unsigned)len, ack);
    }
    notify(NAV_ST_ACK, ack, ev->seq, (uint16_t)(ms > 0xFFFF ? 0xFFFF : ms));
}

static bool ensure_h264_decoder(void)
{
    if (s_h264) return true;
    esp_h264_dec_cfg_sw_t cfg = {
        .pic_type = ESP_H264_RAW_FMT_I420,
    };
    if (esp_h264_dec_sw_new(&cfg, &s_h264) != ESP_H264_ERR_OK) {
        ESP_LOGE(TAG, "nav h264 dec_sw_new failed");
        s_h264 = NULL;
        return false;
    }
    if (esp_h264_dec_open(s_h264) != ESP_H264_ERR_OK) {
        ESP_LOGE(TAG, "nav h264 dec_open failed");
        esp_h264_dec_del(s_h264);
        s_h264 = NULL;
        return false;
    }
    if (esp_h264_dec_sw_get_param_hd(s_h264, &s_h264_param) != ESP_H264_ERR_OK) {
        s_h264_param = NULL;
    }
    ESP_LOGI(TAG, "nav h264 decoder ready");
    return true;
}

static inline uint8_t clamp_u8(int v)
{
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static void i420_to_rgb565(const uint8_t *yuv, uint16_t w, uint16_t h, uint16_t *dst, size_t dst_stride)
{
    const uint8_t *y_plane = yuv;
    const uint8_t *u_plane = yuv + (size_t)w * h;
    const uint8_t *v_plane = u_plane + (size_t)(w / 2) * (h / 2);
    const size_t uv_stride = w / 2;

    for (uint16_t y = 0; y < h; y++) {
        const uint8_t *yr = y_plane + (size_t)y * w;
        const uint8_t *ur = u_plane + (size_t)(y >> 1) * uv_stride;
        const uint8_t *vr = v_plane + (size_t)(y >> 1) * uv_stride;
        uint16_t *dr = dst + (size_t)y * dst_stride;
        for (uint16_t x = 0; x < w; x += 2) {
            const int u = (int)ur[x >> 1] - 128;
            const int v = (int)vr[x >> 1] - 128;
            const int rv = (359 * v) >> 8;
            const int guv = (88 * u + 183 * v) >> 8;
            const int bu = (454 * u) >> 8;

            const int y0 = yr[x];
            const uint8_t r0 = clamp_u8(y0 + rv);
            const uint8_t g0 = clamp_u8(y0 - guv);
            const uint8_t b0 = clamp_u8(y0 + bu);
            dr[x] = (uint16_t)(((r0 & 0xF8) << 8) | ((g0 & 0xFC) << 3) | (b0 >> 3));

            const int y1 = yr[x + 1];
            const uint8_t r1 = clamp_u8(y1 + rv);
            const uint8_t g1 = clamp_u8(y1 - guv);
            const uint8_t b1 = clamp_u8(y1 + bu);
            dr[x + 1] = (uint16_t)(((r1 & 0xF8) << 8) | ((g1 & 0xFC) << 3) | (b1 >> 3));
        }
    }
}

static void handle_h264(const nav_evt_t *ev)
{
    const int64_t t0 = esp_timer_get_time();
    const uint32_t len = s_got;
    uint8_t ack = NAV_ACK_OK;

    if (!s_ppa) {
        ack = NAV_ACK_DECODE;
    } else if (s_got != s_expect) {
        ack = NAV_ACK_TRUNCATED;
    } else if (!ensure_h264_decoder()) {
        ack = NAV_ACK_DECODE;
    } else {
        esp_h264_dec_in_frame_t in = {
            .raw_data = { s_stage, len },
        };
        esp_h264_dec_out_frame_t out = { 0 };
        bool got_pic = false;
        uint16_t pic_w = s_frame_w;
        uint16_t pic_h = s_frame_h;

        while (in.raw_data.len > 0) {
            esp_h264_err_t e = esp_h264_dec_process(s_h264, &in, &out);
            if (e != ESP_H264_ERR_OK) {
                ESP_LOGW(TAG, "nav h264 dec err=%d (%u B)", (int)e, (unsigned)len);
                ack = NAV_ACK_DECODE;
                break;
            }
            if (out.out_size > 0 && out.outbuf) {
                esp_h264_resolution_t res = { 0 };
                if (s_h264_param &&
                    esp_h264_dec_get_resolution(s_h264_param, &res) == ESP_H264_ERR_OK &&
                    res.width > 0 && res.height > 0) {
                    pic_w = (uint16_t)res.width;
                    pic_h = (uint16_t)res.height;
                }
                got_pic = true;
            }
            if (in.consume == 0) break;
            in.raw_data.buffer += in.consume;
            in.raw_data.len    -= in.consume;
            in.consume = 0;
        }

        if (ack == NAV_ACK_OK && got_pic) {
            if (ui_mode_get() != UI_MODE_NAV) {
                ack = NAV_ACK_HIDDEN;
            } else {
                uint16_t *dst = nav_screen_back_buffer();
                if (!dst) {
                    ack = NAV_ACK_BUSY;
                } else if (!ensure_decode_buffer(pic_w, pic_h)) {
                    ack = NAV_ACK_DECODE;
                } else {
                    const size_t dst_bytes = nav_screen_back_buffer_bytes();
                    i420_to_rgb565(out.outbuf, pic_w, pic_h,
                                   (uint16_t *)s_dec, align_up(pic_w, 16));
                    if (!scale_frame_into(dst, dst_bytes, pic_w, pic_h)) {
                        ack = NAV_ACK_DECODE;
                    } else {
                        esp_cache_msync(dst, dst_bytes,
                                        ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
                        nav_screen_commit();
                    }
                }
            }
        }
    }

    const uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    s_state = ST_IDLE;

    if (ack == NAV_ACK_OK) {
        s_picture_mode = true;
        s_last_frame_us = esp_timer_get_time();
        nav_screen_set_streaming(true);
        nav_screen_set_activity(NULL);
    }
    notify(NAV_ST_ACK, ack, ev->seq, (uint16_t)(ms > 0xFFFF ? 0xFFFF : ms));
}
#endif

static void worker(void *arg)
{
    (void)arg;
#if CONFIG_IDF_TARGET_ESP32P4
    jpeg_decode_engine_cfg_t ecfg = { .intr_priority = 0, .timeout_ms = 400 };
    if (jpeg_new_decoder_engine(&ecfg, &s_jpgd) != ESP_OK) {
        ESP_LOGE(TAG, "jpeg engine init failed — navigator picture frames disabled");
        s_jpgd = NULL;
    }
    ppa_client_config_t pcfg = { .oper_type = PPA_OPERATION_SRM };
    if (ppa_register_client(&pcfg, &s_ppa) != ESP_OK) {
        ESP_LOGE(TAG, "ppa client init failed — navigator picture frames disabled");
        s_ppa = NULL;
    }
#endif
    if (esp_cache_get_alignment(MALLOC_CAP_SPIRAM, &s_cache_line) != ESP_OK ||
        s_cache_line == 0) {
        s_cache_line = 64;
    }

    for (;;) {
        nav_evt_t ev;
        boot_guard_nav_tick();
        /* A render we owe is worth waking up for sooner than the idle
         * cadence — the buffer frees within a screen tick or two. */
        uint32_t wait_ms = NAV_FRAME_MS;
        if (atomic_load(&s_render_owed)) {
            wait_ms = NAV_RENDER_RETRY_MS;
        } else if (s_stats.streaming && s_last_view_us != 0) {
            /* The cadence is start-to-start. Waiting a whole frame AFTER
             * composing turned 23 ms of work + 60 ms sleep into 12 fps,
             * and 60 ms of work + 60 ms sleep into only 8 fps. */
            const int64_t remaining_us = NAV_STEP_MS * 1000LL -
                                        (esp_timer_get_time() - s_last_step_us);
            wait_ms = remaining_us > 0 ? (uint32_t)((remaining_us + 999) / 1000) : 0;
            if (wait_ms > NAV_FRAME_MS) wait_ms = NAV_FRAME_MS;
        }
        TickType_t wait = pdMS_TO_TICKS(wait_ms);
        /* Yield even when composition overruns; never spin ahead of LVGL. */
        if (wait == 0) wait = 1;
        const BaseType_t received = xQueueReceive(s_q, &ev, wait);
        if (atomic_exchange(&s_restyle_pending, false)) {
            nav_tiles_restyle();
            render_view();
        }
        apply_latest_view();
        if (received != pdTRUE) {
            const int64_t now = esp_timer_get_time();
            /* An owed render still has to happen: tiles land while the rider
             * is parked too, and nothing else would ever put them on screen.
             * In picture mode, keep the last Organic Maps frame on screen
             * instead of wiping it with an empty tile canvas when the bike is
             * stationary or the phone screen turns off. */
            if (!s_picture_mode && atomic_load(&s_render_owed)) render_view();
            /* Idle sweep: the app stopped without saying so (screen off, out
             * of range, killed) — stop claiming we are streaming and hand the
             * radio back to its normal duty cycle. */
            /* A parked map now skips identical frames. Fresh VIEW packets
             * still mean the phone is active even when no pixels changed. */
            const int64_t last_activity = s_last_view_us > s_last_frame_us
                                           ? s_last_view_us : s_last_frame_us;
            if (s_stats.streaming && last_activity != 0 &&
                now - last_activity > NAV_IDLE_US) {
                s_stats.streaming = false;
                /* Only the radio is stood down — the picture on screen is
                 * still current, so the placeholder stays away. */
                set_boost(false);
            }
            if (!s_picture_mode) {
                step_view();
                /* Nothing from the phone this pass: a good moment to go to the
                 * card for whatever the view is still missing. */
                prefetch_pass();
            }
            continue;
        }
        switch (ev.kind) {
            case EV_FRAME:
#if CONFIG_IDF_TARGET_ESP32P4
                s_stats.streaming = true;
                nav_screen_set_streaming(true);
                set_boost(true);
                handle_frame(&ev);
#else
                s_state = ST_IDLE;
                notify(NAV_ST_ACK, NAV_ACK_DECODE, ev.seq, 0);
#endif
                break;
            case EV_PATCH:
#if CONFIG_IDF_TARGET_ESP32P4
                s_stats.streaming = true;
                nav_screen_set_streaming(true);
                set_boost(true);
                handle_patch(&ev);
#else
                s_state = ST_IDLE;
                notify(NAV_ST_ACK, NAV_ACK_DECODE, ev.seq, 0);
#endif
                break;
            case EV_H264:
#if CONFIG_IDF_TARGET_ESP32P4
                s_stats.streaming = true;
                nav_screen_set_streaming(true);
                set_boost(true);
                handle_h264(&ev);
#else
                s_state = ST_IDLE;
                notify(NAV_ST_ACK, NAV_ACK_DECODE, ev.seq, 0);
#endif
                break;
            case EV_TILE:
                s_picture_mode = false;
                s_stats.streaming = true;
                nav_screen_set_streaming(true);
                set_boost(true);
                handle_tile(&ev);
                break;
            case EV_ROUTE:
                handle_route(&ev);
                break;
            case EV_VIEW:
                /* The newest VIEW was applied above, even if its wake event
                 * could not fit in the queue. No render here on purpose.
                 * Drawing both on arrival and on
                 * the frame timer made the gaps between frames uneven, and
                 * uneven gaps with a steady dead-reckoning step is exactly
                 * what a stuttering map looks like. The timer draws; this
                 * only moves the target it is chasing. */
                break;
            case EV_CAMERA:
                if (ev.following) {
                    nav_map_pan_reset();
                } else {
                    nav_map_set_camera(ev.lat_e7, ev.lon_e7, ev.zoom);
                }
                if (!s_picture_mode) render_view();
                break;
            case EV_REJECT:
                s_state = ST_IDLE;
                notify(s_rx_kind == RX_TILE ? NAV_ST_TILE_ACK : NAV_ST_ACK,
                       ev.reason, ev.seq, 0);
                break;
            case EV_STOP:
                if (ev.at_us < s_last_view_us) break;
                s_state = ST_IDLE;
                s_picture_mode = false;
                s_stats.streaming = false;
                nav_screen_set_streaming(false);
                set_boost(false);
                break;
            case EV_STATE:
#if !CONFIG_AA_ENABLE
                /* Dashboard-only board: bring the navigator up on the first
                 * greeting of a link. The phone only streams tiles while it is
                 * told the navigator is the live screen, and on the head units
                 * that state comes from the rider's three-finger gesture
                 * between the dashboard and Android Auto. Here there is no AA
                 * to swap with, so a phone that has the map open would sit
                 * greeting a dashboard for ever — which is exactly how this
                 * looked on the bench. The gesture still toggles back. */
                if (ui_mode_get() != UI_MODE_NAV) ui_mode_set(UI_MODE_NAV);
#endif
                notify_state();
                break;
            case EV_DEST:
                notify_dest(ev.lat_e7, ev.lon_e7);
                break;
            case EV_ZOOM:
                notify(NAV_ST_ZOOM, ev.zoom,
                       (uint16_t)(ev.zoom_dir > 0 ? 1 : (ev.zoom_dir < 0 ? 2 : 0)), 0);
                render_view();
                break;
            case EV_LOOK:
                notify_look(ev.following, ev.lat_e7, ev.lon_e7);
                /* The drag already moved what we draw; this redraws from the
                 * tiles we hold, and the phone fills the rest in. */
                render_view();
                break;
            case EV_REDRAW:
                notify(NAV_ST_HEADING, ev.heading, 0, 0);
                render_view();
                break;
            case EV_RESTYLE: /* Wake-up only, handled before apply_latest_view. */
                break;
            case EV_PAN:
#if CONFIG_IDF_TARGET_ESP32P4
                if (s_picture_mode) shift_canvas(ev.dx, ev.dy);
#endif
                notify(NAV_ST_PAN, 0, (uint16_t)ev.dx, (uint16_t)ev.dy);
                break;
            case EV_SEARCH:
                notify_search(ev.query);
                break;
            case EV_FOUND:
                handle_found(&ev);
                break;
        }
        /* Every pass ends here, so the glide keeps its own time rather
         * than only running when nothing else arrived. */
        step_view();
    }
}

/* ---- public API ---- */

void ble_nav_init(void)
{
    if (s_q) return;
    s_stage = heap_caps_aligned_calloc(64, 1, BLE_NAV_MAX_FRAME,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (!s_stage) {
        ESP_LOGE(TAG, "no PSRAM for the %d-byte frame buffer", BLE_NAV_MAX_FRAME);
        return;
    }
    nav_tiles_init();
    s_q = xQueueCreate(8, sizeof(nav_evt_t));
    nav_screen_set_dest_cb(on_dest_picked);
    nav_screen_set_zoom_cb(on_zoom_picked);
    nav_screen_set_pan_cb(on_pan);
    nav_screen_set_heading_cb(on_heading_changed);
    nav_screen_set_style_cb(on_restyle_changed);
    nav_screen_set_look_cb(on_look_changed);
    nav_screen_set_search_cb(on_search_typed);
    nav_tiles_set_evict_cb(on_tile_evicted);
    /* 8 KiB, like the other two workers on this link. Four was enough when
     * this task only memcpy'd, but it now runs libpng — whose simplified read
     * API is generous with the stack — and composes the view on top. A task
     * that overflows here takes the whole device down with it. */
    /* The stack normally comes out of internal RAM. On the ESP32-S3 board that
     * is the scarce resource: by the time the bridge registers its services
     * the largest free block is around 7.5 KB, so this 8 KB task silently
     * failed to start — and nothing checked. The greeting was then written
     * into a queue nobody read, so the phone kept greeting and the panel kept
     * saying it was waiting for the app, with no error anywhere.
     *
     * So: check, and fall back to a stack in PSRAM. That is sound on the board
     * that needs it — it already runs its code from PSRAM
     * (CONFIG_SPIRAM_FETCH_INSTRUCTIONS), which is what keeps the cache
     * enabled across a flash write, and both ALLOW_EXT_MEM options are on. */
    BaseType_t ok = xTaskCreatePinnedToCore(worker, "ble_nav", 8192, NULL,
                                            5, &s_task, 0);
    if (ok != pdPASS) {
        ESP_LOGW(TAG, "no internal RAM for the worker stack "
                      "(free=%u largest=%u) — retrying in PSRAM",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        ok = xTaskCreatePinnedToCoreWithCaps(worker, "ble_nav", 8192, NULL, 5,
                                             &s_task, 0, MALLOC_CAP_SPIRAM);
    }
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "worker task not created — the navigator cannot answer"
                      " the phone; it will greet for ever");
        s_task = NULL;
        return;
    }
    ESP_LOGI(TAG, "ble_nav ready (internal free=%u)",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

void ble_nav_notify_state(void)
{
    if (!s_q) return;
    nav_evt_t ev = { .kind = EV_STATE };
    xQueueSend(s_q, &ev, 0);
}

void ble_nav_get_stats(ble_nav_stats_t *out)
{
    if (!out) return;
    *out = s_stats;
    nav_tiles_stats_t ts;
    nav_tiles_get_stats(&ts);
    out->vector_ok = ts.vector_ok;
    out->vector_last_ms = ts.vector_last_ms;
    /* Worth watching: this task decodes PNGs through libpng and composes the
     * view, so it is the one that would overflow and take the device with it. */
    out->stack_free = s_task
        ? (uint32_t)uxTaskGetStackHighWaterMark(s_task) : 0;
}

void ble_nav_set_link(uint16_t conn, uint16_t ctrl_val_handle)
{
    s_conn = conn;
    s_ctrl_handle = ctrl_val_handle;
    s_state = ST_IDLE;
    s_boosted = false;
    nav_screen_set_phone(true);
    ble_nav_notify_state();
}

void ble_nav_on_disconnect(void)
{
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    s_state = ST_IDLE;
    s_boosted = false;
    s_stats.streaming = false;
    nav_screen_set_phone(false);
    if (s_q) {
        nav_evt_t ev = { .kind = EV_STOP, .at_us = esp_timer_get_time() };
        xQueueSend(s_q, &ev, 0);
    }
}

/* ---- routed from notif_bridge access_cb (NimBLE host task) ---- */

static void reject(uint16_t seq, uint8_t reason)
{
    s_state = ST_IDLE;
    nav_evt_t ev = { .kind = EV_REJECT, .seq = seq, .reason = reason };
    if (s_q) xQueueSend(s_q, &ev, 0);
}

void ble_nav_ctrl_write(const uint8_t *data, uint16_t len)
{
    if (len < 1 || !s_q || !s_stage) {
        /* Silence here was expensive to debug once: with no queue or staging
         * buffer this returns without answering, and the app retries its HELLO
         * forever while the panel sits on "Waiting for the navigator app". */
        ESP_LOGW(TAG, "ctrl write dropped: len=%u q=%d stage=%d",
                 (unsigned)len, s_q ? 1 : 0, s_stage ? 1 : 0);
        return;
    }
    switch (data[0]) {
        case NAV_OP_BEGIN: {
            if (len < NAV_BEGIN_LEN) { reject(0, NAV_ACK_BAD_PARAM); return; }
            const uint16_t w   = (uint16_t)data[1] | ((uint16_t)data[2] << 8);
            const uint16_t h   = (uint16_t)data[3] | ((uint16_t)data[4] << 8);
            const uint32_t tot = (uint32_t)data[5] | ((uint32_t)data[6] << 8) |
                                 ((uint32_t)data[7] << 16) | ((uint32_t)data[8] << 24);
            const uint16_t seq = (uint16_t)data[9] | ((uint16_t)data[10] << 8);
            if (s_state == ST_DECODING) { reject(seq, NAV_ACK_BUSY); return; }
            const int pw = nav_screen_width();
            const int ph = nav_screen_height();
            if (tot == 0 || tot > BLE_NAV_MAX_FRAME ||
                w == 0 || h == 0 || w > pw || h > ph ||
                (w % 16) != 0 || (h % 16) != 0) {
                reject(seq, NAV_ACK_BAD_PARAM);
                return;
            }
            s_frame_w = w;
            s_frame_h = h;
            s_expect = tot;
            s_got = 0;
            s_seq = seq;
            s_rx_kind = RX_FRAME;
            s_state = ST_RECEIVING;
            break;
        }
        case NAV_OP_END: {
            if (len < NAV_END_LEN) return;
            const uint16_t seq = (uint16_t)data[1] | ((uint16_t)data[2] << 8);
            if (s_state != ST_RECEIVING || seq != s_seq || s_rx_kind != RX_FRAME) {
                reject(seq, NAV_ACK_TRUNCATED);
                return;
            }
            s_state = ST_DECODING;
            nav_evt_t ev = { .kind = EV_FRAME, .seq = seq };
            xQueueSend(s_q, &ev, 0);
            break;
        }
        case NAV_OP_PATCH_BEGIN: {
            if (len < NAV_PATCH_BEGIN_LEN) { reject(0, NAV_ACK_BAD_PARAM); return; }
            const uint16_t x   = (uint16_t)data[1] | ((uint16_t)data[2] << 8);
            const uint16_t y   = (uint16_t)data[3] | ((uint16_t)data[4] << 8);
            const uint16_t w   = (uint16_t)data[5] | ((uint16_t)data[6] << 8);
            const uint16_t h   = (uint16_t)data[7] | ((uint16_t)data[8] << 8);
            const uint32_t tot = (uint32_t)data[9] | ((uint32_t)data[10] << 8) |
                                 ((uint32_t)data[11] << 16) | ((uint32_t)data[12] << 24);
            const uint16_t seq = (uint16_t)data[13] | ((uint16_t)data[14] << 8);
            if (s_state == ST_DECODING) { reject(seq, NAV_ACK_BUSY); return; }
            if (tot == 0 || tot > BLE_NAV_MAX_FRAME ||
                w == 0 || h == 0 || (w % 16) != 0 || (h % 16) != 0 ||
                x + w > NAV_CANVAS_W || y + h > NAV_CANVAS_H) {
                reject(seq, NAV_ACK_BAD_PARAM);
                return;
            }
            s_patch_x = x;
            s_patch_y = y;
            s_patch_w = w;
            s_patch_h = h;
            s_expect = tot;
            s_got = 0;
            s_seq = seq;
            s_rx_kind = RX_PATCH;
            s_state = ST_RECEIVING;
            break;
        }
        case NAV_OP_PATCH_END: {
            if (len < NAV_END_LEN) return;
            const uint16_t seq = (uint16_t)data[1] | ((uint16_t)data[2] << 8);
            if (s_state != ST_RECEIVING || seq != s_seq || s_rx_kind != RX_PATCH) {
                reject(seq, NAV_ACK_TRUNCATED);
                return;
            }
            s_state = ST_DECODING;
            nav_evt_t ev = { .kind = EV_PATCH, .seq = seq };
            xQueueSend(s_q, &ev, 0);
            break;
        }
        case NAV_OP_H264_BEGIN: {
            if (len < NAV_BEGIN_LEN) { reject(0, NAV_ACK_BAD_PARAM); return; }
            const uint16_t w   = (uint16_t)data[1] | ((uint16_t)data[2] << 8);
            const uint16_t h   = (uint16_t)data[3] | ((uint16_t)data[4] << 8);
            const uint32_t tot = (uint32_t)data[5] | ((uint32_t)data[6] << 8) |
                                 ((uint32_t)data[7] << 16) | ((uint32_t)data[8] << 24);
            const uint16_t seq = (uint16_t)data[9] | ((uint16_t)data[10] << 8);
            if (s_state == ST_DECODING) { reject(seq, NAV_ACK_BUSY); return; }
            if (tot == 0 || tot > BLE_NAV_MAX_FRAME ||
                w == 0 || h == 0 || (w % 16) != 0 || (h % 16) != 0) {
                reject(seq, NAV_ACK_BAD_PARAM);
                return;
            }
            s_frame_w = w;
            s_frame_h = h;
            s_expect = tot;
            s_got = 0;
            s_seq = seq;
            s_rx_kind = RX_H264;
            s_state = ST_RECEIVING;
            break;
        }
        case NAV_OP_H264_END: {
            if (len < NAV_END_LEN) return;
            const uint16_t seq = (uint16_t)data[1] | ((uint16_t)data[2] << 8);
            if (s_state != ST_RECEIVING || seq != s_seq || s_rx_kind != RX_H264) {
                reject(seq, NAV_ACK_TRUNCATED);
                return;
            }
            s_state = ST_DECODING;
            nav_evt_t ev = { .kind = EV_H264, .seq = seq };
            xQueueSend(s_q, &ev, 0);
            break;
        }
        case NAV_OP_TILE_END:
        case NAV_OP_ROUTE_END:
        case NAV_OP_FOUND_END: {
            if (len < NAV_END_LEN) return;
            const uint16_t seq = (uint16_t)data[1] | ((uint16_t)data[2] << 8);
            const rx_kind_t want = (data[0] == NAV_OP_TILE_END) ? RX_TILE
                                 : (data[0] == NAV_OP_ROUTE_END) ? RX_ROUTE
                                                                 : RX_FOUND;
            if (s_state != ST_RECEIVING || seq != s_seq || s_rx_kind != want) {
                reject(seq, NAV_ACK_TRUNCATED);
                return;
            }
            s_state = ST_DECODING;
            nav_evt_t ev = { .kind = (want == RX_TILE)  ? EV_TILE
                                   : (want == RX_ROUTE) ? EV_ROUTE
                                                        : EV_FOUND,
                             .seq = seq };
            xQueueSend(s_q, &ev, 0);
            break;
        }

        case NAV_OP_ROUTE_BEGIN: {
            if (len < NAV_ROUTE_BEGIN_LEN) { reject(0, NAV_ACK_BAD_PARAM); return; }
            const uint16_t n   = (uint16_t)data[1] | ((uint16_t)data[2] << 8);
            const uint16_t seq = (uint16_t)data[3] | ((uint16_t)data[4] << 8);
            if (s_state == ST_DECODING) { reject(seq, NAV_ACK_BUSY); return; }
            s_route_typed = len >= 6 && data[5] == 1;
            if (len >= 6 && data[5] > 1) { reject(seq, NAV_ACK_BAD_PARAM); return; }
            const uint32_t tot = (uint32_t)n * (s_route_typed ? 9u : 8u);
            if (n == 0) {
                /* No points means the ride is over — the phone has no route
                 * to draw any more. Without this the head unit kept the last
                 * line and the last manoeuvre plate for the rest of the day:
                 * "0.0 km | 0 min" in arrival red over a map with no line on
                 * it, because the remaining stub had gone off screen. */
                nav_route_clear();
                notify(NAV_ST_ACK, NAV_ACK_OK, seq, 0);
                return;
            }
            if (n > NAV_ROUTE_MAX_POINTS || tot > BLE_NAV_MAX_FRAME) {
                reject(seq, NAV_ACK_BAD_PARAM);
                return;
            }
            s_expect = tot;
            s_got = 0;
            s_seq = seq;
            s_rx_kind = RX_ROUTE;
            s_state = ST_RECEIVING;
            nav_screen_set_activity("Loading BT route");
            break;
        }

        case NAV_OP_FOUND_BEGIN: {
            /* [op][u8 count][u16 seq], then DATA with the entries. A count of
             * zero is a valid answer — "nothing found" — and carries no
             * body, so it is acknowledged here and now. */
            if (len < NAV_FOUND_BEGIN_LEN) { reject(0, NAV_ACK_BAD_PARAM); return; }
            const uint8_t  cnt = data[1];
            const uint16_t tot = (uint16_t)data[2] | ((uint16_t)data[3] << 8);
            const uint16_t seq = (uint16_t)data[4] | ((uint16_t)data[5] << 8);
            if (s_state == ST_DECODING) { reject(seq, NAV_ACK_BUSY); return; }
            if (cnt == 0) {
                nav_screen_set_results(NULL, 0);
                notify(NAV_ST_ACK, NAV_ACK_OK, seq, 0);
                return;
            }
            if (cnt > NAV_SEARCH_MAX ||
                tot == 0 || tot > cnt * (9 + NAV_SEARCH_NAME)) {
                reject(seq, NAV_ACK_BAD_PARAM);
                return;
            }
            s_expect = tot;
            s_got = 0;
            s_seq = seq;
            s_rx_kind = RX_FOUND;
            s_state = ST_RECEIVING;
            break;
        }

        case NAV_OP_GUIDE: {
            if (len < NAV_GUIDE_LEN) return;
            nav_guide_t g = {
                .turn = (nav_turn_t)(data[1] < NAV_TURN_COUNT ? data[1]
                                                              : NAV_TURN_STRAIGHT),
                .dist_m = (uint16_t)data[2] | ((uint16_t)data[3] << 8),
                .remaining_m = rd_u32(data + 4),
                .remaining_s = (uint16_t)data[8] | ((uint16_t)data[9] << 8),
                .off_route = (data[10] & 1) != 0,
                .valid = true,
            };
            nav_route_set_guide(&g);
            break;
        }

        case NAV_OP_TILE_BEGIN: {
            if (len < NAV_TILE_BEGIN_LEN) { reject(0, NAV_ACK_BAD_PARAM); return; }
            const uint8_t  fmt = data[1];
            const uint8_t  z   = data[2];
            const uint32_t x   = rd_u32(data + 3);
            const uint32_t y   = rd_u32(data + 7);
            const uint32_t tot = rd_u32(data + 11);
            const uint16_t seq = (uint16_t)data[15] | ((uint16_t)data[16] << 8);
            if (s_state == ST_DECODING) { reject(seq, NAV_ACK_BUSY); return; }
            if (tot == 0 || tot > BLE_NAV_MAX_FRAME || z > 22) {
                reject(seq, NAV_ACK_BAD_PARAM);
                return;
            }
            s_tile_fmt = fmt;
            s_tile_z = z;
            s_tile_x = x;
            s_tile_y = y;
            s_expect = tot;
            s_got = 0;
            s_seq = seq;
            s_rx_kind = RX_TILE;
            s_state = ST_RECEIVING;
            nav_screen_set_activity("Loading BT map");
            break;
        }

        case NAV_OP_VIEW: {
            if (len < NAV_VIEW_LEN) return;
            const int32_t lat_e7 = (int32_t)rd_u32(data + 1);
            const int32_t lon_e7 = (int32_t)rd_u32(data + 5);
            const uint8_t zoom = data[9];
            const uint16_t heading = (uint16_t)data[10] | ((uint16_t)data[11] << 8);
            if (zoom > 22) return;
            /* Speed arrived later than the rest of the message; a phone that
             * does not send it simply gets no dead reckoning. */
            const uint16_t speed_cms = (len >= NAV_VIEW_LEN_SPEED)
                ? (uint16_t)data[12] | ((uint16_t)data[13] << 8) : 0;
            portENTER_CRITICAL(&s_view_mux);
            s_latest_view.lat = lat_e7;
            s_latest_view.lon = lon_e7;
            s_latest_view.zoom = zoom;
            s_latest_view.heading = heading;
            s_latest_view.speed = speed_cms;
            s_latest_view.at_us = esp_timer_get_time();
            s_latest_view.pending = true;
            portEXIT_CRITICAL(&s_view_mux);
            nav_evt_t ev = { .kind = EV_VIEW };
            xQueueSend(s_q, &ev, 0);
            break;
        }
        case NAV_OP_CAMERA: {
            if (len < 10) return;
            const int32_t lat_e7 = (int32_t)rd_u32(data + 1);
            const int32_t lon_e7 = (int32_t)rd_u32(data + 5);
            const uint8_t zbyte = data[9];
            const bool follow = (zbyte & 0x80) != 0;
            const uint8_t zoom = zbyte & 0x7F;
            if (zoom > 22) return;
            nav_evt_t ev = { .kind = EV_CAMERA, .lat_e7 = lat_e7, .lon_e7 = lon_e7,
                             .zoom = zoom, .following = follow };
            xQueueSend(s_q, &ev, 0);
            break;
        }
        case NAV_OP_PHONE_BATT: {
            /* No event: the setter only stores atomics and the LVGL tick
             * draws the plate. */
            if (len < 2) return;
            const bool charging = (len >= 3) && (data[2] & 1) != 0;
            nav_screen_set_phone_battery((int)data[1], charging);
            break;
        }
        case NAV_OP_STOP: {
            s_state = ST_IDLE;
            nav_evt_t ev = { .kind = EV_STOP, .at_us = esp_timer_get_time() };
            xQueueSend(s_q, &ev, 0);
            break;
        }
        case NAV_OP_HELLO: {
            nav_evt_t ev = { .kind = EV_STATE };
            xQueueSend(s_q, &ev, 0);
            break;
        }
        default:
            break;
    }
}

void ble_nav_data_write(const uint8_t *data, uint16_t len)
{
    if (s_state != ST_RECEIVING || !s_stage || len == 0) return;
    if (s_rx_kind == RX_TILE) nav_screen_set_activity("Loading BT map");
    if (s_rx_kind == RX_ROUTE) nav_screen_set_activity("Loading BT route");
    if (s_got + len > s_expect) {
        /* More than promised: the sender and we disagree about this one, so
         * drop it rather than decode a mixture of two. */
        s_got = s_expect + 1;   /* the handler sees the mismatch */
        s_state = ST_RECEIVING;
        return;
    }
    memcpy(s_stage + s_got, data, len);
    s_got += len;
}
