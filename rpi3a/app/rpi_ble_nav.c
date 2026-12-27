#define _DEFAULT_SOURCE
#include "ble_nav.h"
#include "nav_map.h"
#include "nav_route.h"
#include "nav_screen.h"
#include "nav_style.h"
#include "nav_tile_store.h"
#include "nav_tiles.h"
#include "rpi_tick.h"
#include "rpi_vesc.h"
#include "pal_time.h"
#include "vesc_can/vesc_rt_data.h"
#include "vesc_battery_calc.h"

#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Provided by rpi_ble_gatt.c to emit PropertiesChanged on svc1/chr9 (NAV-CTRL 000B). */
extern void rpi_ble_gatt_notify_nav_ctrl(const uint8_t *data, size_t len);

/* ---------- Protocol opcodes (mirrors main/ble_nav.h & nav_stream.dart) ---------- */
#define OP_STOP        0x03
#define OP_HELLO       0x04
#define OP_TILE_BEGIN  0x05
#define OP_TILE_END    0x06
#define OP_VIEW        0x07
#define OP_ROUTE_BEGIN 0x08
#define OP_ROUTE_END   0x09
#define OP_GUIDE       0x0A
#define OP_FOUND_BEGIN 0x0B
#define OP_FOUND_END   0x0C
#define OP_PHONE_BATT  0x12
#define OP_TILE_CHECK  0x13

#define ST_STATE       0x10
#define ST_TILE_ACK    0x12
#define ST_DEST        0x13
#define ST_DROPPED     0x14
#define ST_ZOOM        0x15
#define ST_SEARCH      0x16
#define ST_EMPTY       0x17
#define ST_LOOK        0x18
#define ST_SOURCE      0x19
#define ST_TILE_HAVE   0x1C

#define STAGE_MAX_BYTES (128 * 1024)

enum {
    STAGE_NONE = 0,
    STAGE_TILE,
    STAGE_ROUTE,
    STAGE_FOUND,
};

static pthread_mutex_t s_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_cv  = PTHREAD_COND_INITIALIZER;
static volatile bool   s_running = false;
static pthread_t       s_worker;
static bool            s_inited = false;

static uint8_t  s_stage_buf[STAGE_MAX_BYTES];
static int      s_stage_kind = STAGE_NONE;
static uint32_t s_stage_expected = 0;
static uint32_t s_stage_got = 0;
static uint16_t s_stage_seq = 0;
static uint8_t  s_tile_fmt = 0;
static uint8_t  s_tile_z = 0;
static uint32_t s_tile_x = 0, s_tile_y = 0;
static bool     s_route_typed = false;
static uint8_t  s_found_count = 0;

static volatile bool s_dirty_render = false;
static volatile bool s_dirty_restyle = false;
static volatile bool s_streaming = false;
static ble_nav_stats_t s_stats;

static inline uint16_t rd_u16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static inline uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline int32_t rd_i32(const uint8_t *p) { return (int32_t)rd_u32(p); }
static inline void wr_u16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void wr_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void send_status6(uint8_t st, uint8_t a, uint16_t b, uint16_t c)
{
    uint8_t f[6];
    f[0] = st;
    f[1] = a;
    wr_u16(&f[2], b);
    wr_u16(&f[4], c);
    rpi_ble_gatt_notify_nav_ctrl(f, sizeof(f));
}

static void on_tile_evicted(uint8_t z, uint32_t x, uint32_t y)
{
    uint8_t f[10];
    f[0] = ST_DROPPED;
    f[1] = z;
    wr_u32(&f[2], x);
    wr_u32(&f[6], y);
    rpi_ble_gatt_notify_nav_ctrl(f, sizeof(f));
}

static void on_dest_cb(int32_t lat_e7, int32_t lon_e7)
{
    uint8_t f[9];
    f[0] = ST_DEST;
    wr_u32(&f[1], (uint32_t)lat_e7);
    wr_u32(&f[5], (uint32_t)lon_e7);
    rpi_ble_gatt_notify_nav_ctrl(f, sizeof(f));
}

static void on_look_cb(bool following, int32_t lat_e7, int32_t lon_e7)
{
    uint8_t f[10];
    f[0] = ST_LOOK;
    f[1] = following ? 0 : 1;
    wr_u32(&f[2], (uint32_t)lat_e7);
    wr_u32(&f[6], (uint32_t)lon_e7);
    rpi_ble_gatt_notify_nav_ctrl(f, sizeof(f));
}

static void on_search_cb(const char *query)
{
    if (!query) return;
    size_t len = strlen(query);
    if (len > NAV_SEARCH_QUERY) len = NAV_SEARCH_QUERY;
    uint8_t f[2 + NAV_SEARCH_QUERY];
    f[0] = ST_SEARCH;
    f[1] = (uint8_t)len;
    memcpy(&f[2], query, len);
    rpi_ble_gatt_notify_nav_ctrl(f, 2 + len);
}

static void on_zoom_cb(uint8_t zoom, int8_t delta)
{
    (void)delta;
    nav_map_set_zoom(zoom);
    send_status6(ST_ZOOM, zoom, 0, 0);
    pthread_mutex_lock(&s_mtx);
    s_dirty_render = true;
    pthread_cond_signal(&s_cv);
    pthread_mutex_unlock(&s_mtx);
}

static void on_pan_cb(int16_t dx, int16_t dy)
{
    nav_map_pan(dx, dy);
    pthread_mutex_lock(&s_mtx);
    s_dirty_render = true;
    pthread_cond_signal(&s_cv);
    pthread_mutex_unlock(&s_mtx);
}

static void on_heading_cb(int degrees)
{
    nav_map_set_heading_override(degrees);
    pthread_mutex_lock(&s_mtx);
    s_dirty_render = true;
    pthread_cond_signal(&s_cv);
    pthread_mutex_unlock(&s_mtx);
}

static void on_style_cb(void)
{
    pthread_mutex_lock(&s_mtx);
    s_dirty_restyle = true;
    s_dirty_render = true;
    pthread_cond_signal(&s_cv);
    pthread_mutex_unlock(&s_mtx);
}

void ble_nav_notify_state(void)
{
    bool active = nav_screen_active();
    uint8_t zmin = 0, zmax = 0;
    bool has_vec = nav_tile_store_vector_ready();
    if (has_vec) nav_tile_store_vector_zooms(&zmin, &zmax);
    uint8_t mode = 0x04; /* bit2 = typed route points supported */
    if (active) mode |= 0x01;
    if (has_vec) mode |= 0x02;
    send_status6(ST_STATE, mode, active ? 1 : 0, BLE_NAV_MAX_DATA);
    if (has_vec) {
        send_status6(ST_SOURCE, 1, zmin, zmax);
    }
}

static void process_found_payload(const uint8_t *buf, size_t len, uint8_t count)
{
    nav_search_hit_t hits[NAV_SEARCH_MAX];
    size_t n = 0;
    size_t off = 0;
    while (n < count && n < NAV_SEARCH_MAX && off + 9 <= len) {
        hits[n].lat_e7 = rd_i32(buf + off);
        hits[n].lon_e7 = rd_i32(buf + off + 4);
        uint8_t nlen = buf[off + 8];
        off += 9;
        if (off + nlen > len) break;
        size_t copy = nlen < (NAV_SEARCH_NAME - 1) ? nlen : (NAV_SEARCH_NAME - 1);
        memcpy(hits[n].name, buf + off, copy);
        hits[n].name[copy] = '\0';
        off += nlen;
        n++;
    }
    nav_screen_set_results(hits, n);
}

void ble_nav_ctrl_write(const uint8_t *data, uint16_t len)
{
    if (!data || len < 1) return;
    uint8_t op = data[0];

    pthread_mutex_lock(&s_mtx);
    switch (op) {
    case OP_HELLO:
        fprintf(stderr, "rpi_ble_nav: OP_HELLO received (active=%d tiles=%u)\n",
                nav_screen_active() ? 1 : 0, (unsigned)s_stats.tiles_ok);
        nav_screen_set_phone(true);
        ble_nav_notify_state();
        if (s_stats.tiles_ok == 0) {
            send_status6(ST_EMPTY, 0, 0, 0);
        }
        break;
    case OP_STOP:
        s_streaming = false;
        s_stage_kind = STAGE_NONE;
        nav_screen_set_streaming(false);
        break;
    case OP_TILE_BEGIN:
        if (len >= 16) {
            uint8_t  fmt = data[1];
            uint8_t  z   = data[2];
            uint32_t x   = rd_u32(data + 3);
            uint32_t y   = rd_u32(data + 7);
            uint32_t tlen = rd_u32(data + 11);
            uint16_t seq = rd_u16(data + 15 - 1); /* wait: byte 15..16 -> len >= 17 */
            (void)seq;
            if (len >= 17) {
                seq = rd_u16(data + 15);
            } else {
                seq = 0;
            }
            if (tlen > STAGE_MAX_BYTES) {
                s_stage_kind = STAGE_NONE;
                send_status6(ST_TILE_ACK, NAV_ACK_BAD_PARAM, seq, 0);
            } else {
                s_stage_kind = STAGE_TILE;
                s_tile_fmt = fmt;
                s_tile_z = z;
                s_tile_x = x;
                s_tile_y = y;
                s_stage_expected = tlen;
                s_stage_got = 0;
                s_stage_seq = seq;
            }
        }
        break;
    case OP_TILE_END: {
        uint16_t seq = (len >= 3) ? rd_u16(data + 1) : s_stage_seq;
        if (s_stage_kind != STAGE_TILE || s_stage_got != s_stage_expected) {
            s_stage_kind = STAGE_NONE;
            send_status6(ST_TILE_ACK, NAV_ACK_TRUNCATED, seq, 0);
        } else {
            int64_t t0 = pal_time_us();
            bool ok = nav_tiles_put(s_tile_z, s_tile_x, s_tile_y, s_tile_fmt,
                                    s_stage_buf, s_stage_got);
            uint16_t ms = (uint16_t)((pal_time_us() - t0) / 1000);
            if (ok) {
                s_stats.tiles_ok++;
                s_stats.tile_last_bytes = s_stage_got;
                s_stats.tile_last_ms = ms;
                /* nav_tiles_put() already persisted the tile into /vescfs/navtiles */
                send_status6(ST_TILE_ACK, NAV_ACK_OK, seq, ms);
                s_dirty_render = true;
                pthread_cond_signal(&s_cv);
            } else {
                s_stats.tiles_failed++;
                send_status6(ST_TILE_ACK, NAV_ACK_DECODE, seq, ms);
            }
            s_stage_kind = STAGE_NONE;
        }
        break;
    }
    case OP_VIEW:
        if (len >= 12) {
            int32_t  lat = rd_i32(data + 1);
            int32_t  lon = rd_i32(data + 5);
            uint8_t  z   = data[9];
            uint16_t hdg = rd_u16(data + 10);
            uint16_t spd = (len >= 14) ? rd_u16(data + 12) : 0;
            if (s_stats.views == 0) {
                fprintf(stderr, "rpi_ble_nav: first OP_VIEW lat=%d lon=%d z=%u hdg=%u spd=%u\n",
                        (int)lat, (int)lon, z, hdg, spd);
            }
            nav_map_set_view(lat, lon, z, hdg);
            nav_map_set_speed(spd);
            nav_screen_set_phone(true);
            nav_screen_set_streaming(true);
            nav_screen_position_received();
            s_streaming = true;
            s_stats.views++;
            s_dirty_render = true;
            pthread_cond_signal(&s_cv);
        }
        break;
    case OP_ROUTE_BEGIN:
        if (len >= 5) {
            uint16_t pts = rd_u16(data + 1);
            uint16_t seq = rd_u16(data + 3);
            bool typed = (len >= 6 && data[5] == 1);
            if (pts == 0) {
                nav_route_clear();
                s_stage_kind = STAGE_NONE;
                s_dirty_render = true;
                pthread_cond_signal(&s_cv);
            } else {
                uint32_t need = (uint32_t)pts * (typed ? 9U : 8U);
                if (need <= STAGE_MAX_BYTES) {
                    s_stage_kind = STAGE_ROUTE;
                    s_stage_expected = need;
                    s_stage_got = 0;
                    s_stage_seq = seq;
                    s_route_typed = typed;
                } else {
                    s_stage_kind = STAGE_NONE;
                }
            }
        }
        break;
    case OP_ROUTE_END:
        if (s_stage_kind == STAGE_ROUTE && s_stage_got == s_stage_expected) {
            nav_route_set(s_stage_buf, s_stage_got, s_route_typed);
            s_dirty_render = true;
            pthread_cond_signal(&s_cv);
        }
        s_stage_kind = STAGE_NONE;
        break;
    case OP_GUIDE:
        if (len >= 11) {
            nav_guide_t g = {0};
            g.turn        = (data[1] < NAV_TURN_COUNT) ? (nav_turn_t)data[1] : NAV_TURN_STRAIGHT;
            g.dist_m      = rd_u16(data + 2);
            g.remaining_m = rd_u32(data + 4);
            g.remaining_s = rd_u16(data + 8);
            g.off_route   = (data[10] & 0x01) != 0;
            g.valid       = true;
            nav_route_set_guide(&g);
            s_dirty_render = true;
            pthread_cond_signal(&s_cv);
        }
        break;
    case OP_FOUND_BEGIN:
        if (len >= 6) {
            s_found_count = data[1];
            uint16_t bytes = rd_u16(data + 2);
            s_stage_seq = rd_u16(data + 4);
            if (s_found_count == 0) {
                nav_screen_set_results(NULL, 0);
                s_stage_kind = STAGE_NONE;
            } else if (bytes <= STAGE_MAX_BYTES) {
                s_stage_kind = STAGE_FOUND;
                s_stage_expected = bytes;
                s_stage_got = 0;
            } else {
                s_stage_kind = STAGE_NONE;
            }
        }
        break;
    case OP_FOUND_END:
        if (s_stage_kind == STAGE_FOUND && s_stage_got == s_stage_expected) {
            process_found_payload(s_stage_buf, s_stage_got, s_found_count);
        }
        s_stage_kind = STAGE_NONE;
        break;
    case OP_PHONE_BATT:
        if (len >= 3) {
            nav_screen_set_phone_battery((int)data[1], (data[2] & 0x01) != 0);
        }
        break;
    case OP_TILE_CHECK:
        /* Batch disk/RAM cache probe: [0x13, z(u8), x0(u32 LE), y0(u32 LE), w(u8), h(u8)]
         * Replies with ST_TILE_HAVE (20 bytes) containing a 64-bit presence mask so
         * Cycleway skips re-sending tiles already cached on /vescfs/navtiles. */
        if (len >= 12) {
            uint8_t  z  = data[1];
            uint32_t x0 = rd_u32(data + 2);
            uint32_t y0 = rd_u32(data + 6);
            uint8_t  w  = data[10];
            uint8_t  h  = data[11];
            if (w > 0 && h > 0 && (uint32_t)w * (uint32_t)h <= 64U && z <= 22) {
                uint32_t n = 1U << z;
                uint64_t mask = 0;
                for (uint8_t dy = 0; dy < h; dy++) {
                    uint32_t ty = y0 + dy;
                    if (ty >= n) continue;
                    for (uint8_t dx = 0; dx < w; dx++) {
                        uint32_t tx = (x0 + dx) & (n - 1U);
                        if (nav_tiles_have(z, tx, ty) || nav_tile_store_has(z, tx, ty)) {
                            mask |= (1ULL << ((uint32_t)dy * w + dx));
                        }
                    }
                }
                uint8_t rsp[20];
                rsp[0]  = ST_TILE_HAVE;
                rsp[1]  = z;
                wr_u32(rsp + 2, x0);
                wr_u32(rsp + 6, y0);
                rsp[10] = w;
                rsp[11] = h;
                for (int bi = 0; bi < 8; bi++) rsp[12 + bi] = (uint8_t)(mask >> (bi * 8));
                rpi_ble_gatt_notify_nav_ctrl(rsp, sizeof(rsp));
            }
        }
        break;
    default:
        break;
    }
    pthread_mutex_unlock(&s_mtx);
}

void ble_nav_data_write(const uint8_t *data, uint16_t len)
{
    if (!data || len == 0) return;
    pthread_mutex_lock(&s_mtx);
    if (s_stage_kind != STAGE_NONE && s_stage_got + len <= STAGE_MAX_BYTES) {
        memcpy(s_stage_buf + s_stage_got, data, len);
        s_stage_got += len;
    }
    pthread_mutex_unlock(&s_mtx);
}

void ble_nav_set_link(uint16_t conn_handle, uint16_t ctrl_val_handle)
{
    (void)conn_handle; (void)ctrl_val_handle;
    nav_screen_set_phone(true);
}

void ble_nav_on_disconnect(void)
{
    pthread_mutex_lock(&s_mtx);
    s_streaming = false;
    s_stage_kind = STAGE_NONE;
    pthread_mutex_unlock(&s_mtx);
    nav_screen_set_streaming(false);
    nav_screen_set_phone(false);
}

void ble_nav_get_stats(ble_nav_stats_t *out)
{
    if (!out) return;
    pthread_mutex_lock(&s_mtx);
    *out = s_stats;
    out->streaming = s_streaming;
    pthread_mutex_unlock(&s_mtx);
}

static void *nav_render_worker(void *arg)
{
    (void)arg;
    uint32_t last_ms = rpi_tick_ms();

    while (s_running) {
        usleep(80000); /* ~12.5 Hz smooth dead-reckoning & redraw when active */
        if (!nav_screen_active()) continue;

        uint32_t now = rpi_tick_ms();
        uint32_t dt = now - last_ms;
        last_ms = now;
        if (dt > 500U) dt = 500U;

        pthread_mutex_lock(&s_mtx);
        bool restyle = s_dirty_restyle;
        s_dirty_restyle = false;
        bool need = s_dirty_render || restyle;
        s_dirty_render = false;
        pthread_mutex_unlock(&s_mtx);

        if (restyle) {
            nav_tiles_restyle();
        }
        nav_map_dead_reckon(dt);
        if (!need && !nav_map_pose_changed()) continue;

        /* Preload any missing visible tiles (detail zoom + coarse z-2 fallback) from /vescfs/navtiles */
        uint8_t vz = 0;
        int64_t x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        if (nav_map_view_tiles(&vz, &x0, &x1, &y0, &y1)) {
            int64_t n = (int64_t)1 << vz;
            for (int64_t ty = y0; ty <= y1; ty++) {
                if (ty < 0 || ty >= n) continue;
                for (int64_t tx = x0; tx <= x1; tx++) {
                    uint32_t wx = (uint32_t)(((tx % n) + n) % n);
                    if (!nav_tiles_have(vz, wx, (uint32_t)ty)) {
                        nav_tiles_load_cached(vz, wx, (uint32_t)ty);
                    }
                }
            }
            if (vz >= 13) {
                uint8_t cz = (uint8_t)(vz - 2);
                int64_t cn = (int64_t)1 << cz;
                int64_t cx0 = x0 >> 2, cx1 = x1 >> 2;
                int64_t cy0 = y0 >> 2, cy1 = y1 >> 2;
                for (int64_t ty = cy0; ty <= cy1; ty++) {
                    if (ty < 0 || ty >= cn) continue;
                    for (int64_t tx = cx0; tx <= cx1; tx++) {
                        uint32_t wx = (uint32_t)(((tx % cn) + cn) % cn);
                        if (!nav_tiles_have(cz, wx, (uint32_t)ty)) {
                            nav_tiles_load_cached(cz, wx, (uint32_t)ty);
                        }
                    }
                }
            }
        }

        uint16_t *fb = nav_screen_back_buffer();
        if (!fb) continue;

        int w = nav_screen_width();
        int h = nav_screen_height();
        int wanted = 0;
        int64_t t0 = pal_time_us();
        int have = nav_map_render(fb, w, h, &wanted);
        uint32_t us = (uint32_t)(pal_time_us() - t0);

        nav_screen_set_map_coverage(have, wanted);
        nav_screen_commit();

        pthread_mutex_lock(&s_mtx);
        s_stats.renders++;
        s_stats.compose_us = us;
        s_stats.render_last_ms = us / 1000U;
        s_stats.last_have = have;
        s_stats.last_wanted = wanted;
        pthread_mutex_unlock(&s_mtx);
    }
    return NULL;
}

void ble_nav_init(void)
{
    if (s_inited) return;
    s_inited = true;

    nav_tiles_set_evict_cb(on_tile_evicted);
    nav_screen_set_dest_cb(on_dest_cb);
    nav_screen_set_look_cb(on_look_cb);
    nav_screen_set_search_cb(on_search_cb);
    nav_screen_set_zoom_cb(on_zoom_cb);
    nav_screen_set_pan_cb(on_pan_cb);
    nav_screen_set_heading_cb(on_heading_cb);
    nav_screen_set_style_cb(on_style_cb);

    s_running = true;
    pthread_create(&s_worker, NULL, nav_render_worker, NULL);
    fprintf(stderr, "rpi_ble_nav: navigator worker started (SD cache at /vescfs/navtiles)\n");
}

/* ---------- Live VESC/settings glue for main/nav_screen.c ---------- */
#include "settings_wrapper.h"

uint8_t settings_get_battery_calc_mode(void)
{
    return settings_wrapper_get_battery_calc_mode();
}

bool settings_get_use_imperial(void)
{
    return settings_wrapper_get_use_imperial();
}

float battery_calc_display_percentage(float vesc_level, float ah_used, float ah_charged)
{
    (void)vesc_level; (void)ah_used; (void)ah_charged;
    int soc = 0;
    bool valid = false;
    rpi_vesc_get_hud(NULL, &soc, &valid, NULL);
    return valid ? (float)soc : NAN;
}
