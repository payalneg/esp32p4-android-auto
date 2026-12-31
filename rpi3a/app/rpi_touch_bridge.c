#include "touch_input.h"
#include "aa_service.h"
#include "mic_capture.h"
#include "pal_time.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

extern uint64_t rpi_evdev_last_syn_us(void);

static uint64_t mono_us_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

static pthread_mutex_t s_mtx = PTHREAD_MUTEX_INITIALIZER;
static touch_send_fn   s_aa_cb = NULL;
static void           *s_aa_ctx = NULL;
static _Atomic touch_mode_t s_mode = TOUCH_MODE_LVGL;
static _Atomic unsigned s_touch_epoch = 0;
static bool            s_aa_pressed = false;

esp_err_t touch_input_start(touch_send_fn cb, void *ctx)
{
    pthread_mutex_lock(&s_mtx);
    s_aa_cb  = cb;
    s_aa_ctx = ctx;
    atomic_fetch_add(&s_touch_epoch, 1);
    pthread_mutex_unlock(&s_mtx);
    return ESP_OK;
}

void touch_input_stop(void)
{
    pthread_mutex_lock(&s_mtx);
    s_aa_cb  = NULL;
    s_aa_ctx = NULL;
    s_aa_pressed = false;
    atomic_fetch_add(&s_touch_epoch, 1);
    pthread_mutex_unlock(&s_mtx);
}

void touch_input_set_mode(touch_mode_t mode)
{
    if (atomic_exchange(&s_mode, mode) != mode) atomic_fetch_add(&s_touch_epoch, 1);
}

touch_mode_t rpi_touch_get_mode(void)
{
    return s_mode;
}

void rpi_touch_forward_to_aa(uint16_t x, uint16_t y, bool pressed)
{
    if (s_mode != TOUCH_MODE_AA) return;

    pthread_mutex_lock(&s_mtx);
    touch_send_fn cb  = s_aa_cb;
    void         *ctx = s_aa_ctx;
    pthread_mutex_unlock(&s_mtx);

    if (!cb) return;

    uint64_t ts = (uint64_t)pal_time_us();
    if (pressed && !s_aa_pressed) {
        s_aa_pressed = true;
        cb(ts, TOUCH_ACTION_PRESS, x, y, ctx);
    } else if (pressed && s_aa_pressed) {
        cb(ts, TOUCH_ACTION_DRAG, x, y, ctx);
    } else if (!pressed && s_aa_pressed) {
        s_aa_pressed = false;
        cb(ts, TOUCH_ACTION_RELEASE, x, y, ctx);
    }
}

/* Multi-touch state machine for Android Auto (up to 2 simultaneous fingers for
 * pinch-to-zoom in Google Maps / Waze; AAP actions: 0=PRESS, 1=RELEASE,
 * 2=DRAG, 5=POINTER_DOWN, 6=POINTER_UP). */
#define AA_MT_MAX 2
static aa_touch_pt_t s_mt_prev[AA_MT_MAX];
static int           s_mt_prev_cnt = 0;
static unsigned      s_mt_epoch = 0;

static esp_err_t mt_send(uint64_t ts, uint32_t action, uint32_t index,
                         const aa_touch_pt_t *pts, size_t count)
{
    uint64_t t_pre = mono_us_now();
    esp_err_t rc = aa_service_send_multitouch(ts, action, index, pts, count);
    if (action != 2 || rc != ESP_OK) {
        uint64_t t_post = mono_us_now();
        uint64_t syn = rpi_evdev_last_syn_us();
        long long syn_dt = (syn > 0 && t_post >= syn) ? (long long)(t_post - syn) : -1;
        fprintf(stderr, "rpi_touch: AA event action=%u count=%u rc=%d syn_us=%lld tx_us=%llu\n",
                action, (unsigned)count, (int)rc, syn_dt, (unsigned long long)(t_post - t_pre));
    }
    return rc;
}

static int mt_find_id(const aa_touch_pt_t *arr, int cnt, uint8_t id)
{
    for (int i = 0; i < cnt; i++) {
        if (arr[i].id == id) return i;
    }
    return -1;
}

void rpi_touch_forward_mt_to_aa(const uint16_t *xs, const uint16_t *ys,
                                const uint8_t *ids, int count)
{
    unsigned epoch = atomic_load(&s_touch_epoch);
    if (epoch != s_mt_epoch) {
        s_mt_epoch = epoch;
        s_mt_prev_cnt = 0;
    }
    if (s_mode != TOUCH_MODE_AA) {
        s_mt_prev_cnt = 0;
        return;
    }
    if (count < 0) count = 0;
    if (count > AA_MT_MAX) count = AA_MT_MAX;

    aa_touch_pt_t cur[AA_MT_MAX];
    for (int i = 0; i < count; i++) {
        cur[i].x  = xs[i];
        cur[i].y  = ys[i];
        cur[i].id = ids[i];
    }

    uint64_t ts = (uint64_t)pal_time_us();

    /* 1) Handle lifted pointers one by one */
    while (s_mt_prev_cnt > 0) {
        int lifted = -1;
        for (int i = 0; i < s_mt_prev_cnt; i++) {
            if (mt_find_id(cur, count, s_mt_prev[i].id) < 0) {
                lifted = i;
                break;
            }
        }
        if (lifted < 0) break;

        if (s_mt_prev_cnt == 1) {
            mt_send(ts, 1 /* RELEASE */, 0, s_mt_prev, 1);
            s_mt_prev_cnt = 0;
        } else {
            mt_send(ts, 6 /* POINTER_UP */, (uint32_t)lifted,
                                       s_mt_prev, (size_t)s_mt_prev_cnt);
            for (int j = lifted; j + 1 < s_mt_prev_cnt; j++) s_mt_prev[j] = s_mt_prev[j + 1];
            s_mt_prev_cnt--;
        }
    }

    /* 2) Handle newly pressed pointers one by one */
    bool sent_down = false;
    for (int i = 0; i < count; i++) {
        if (mt_find_id(s_mt_prev, s_mt_prev_cnt, cur[i].id) >= 0) continue;
        if (s_mt_prev_cnt >= AA_MT_MAX) break;
        int idx = s_mt_prev_cnt;
        s_mt_prev[s_mt_prev_cnt++] = cur[i];
        if (s_mt_prev_cnt == 1) {
            mt_send(ts, 0 /* PRESS */, 0, s_mt_prev, 1);
        } else {
            mt_send(ts, 5 /* POINTER_DOWN */, (uint32_t)idx,
                                       s_mt_prev, (size_t)s_mt_prev_cnt);
        }
        sent_down = true;
    }

    /* 3) Update coordinates of active pointers and emit DRAG if moved */
    if (s_mt_prev_cnt > 0 && count > 0) {
        bool moved = false;
        for (int i = 0; i < s_mt_prev_cnt; i++) {
            int ci = mt_find_id(cur, count, s_mt_prev[i].id);
            if (ci >= 0) {
                if (s_mt_prev[i].x != cur[ci].x || s_mt_prev[i].y != cur[ci].y) {
                    s_mt_prev[i].x = cur[ci].x;
                    s_mt_prev[i].y = cur[ci].y;
                    moved = true;
                }
            }
        }
        if (moved && !sent_down) {
            mt_send(ts, 2 /* DRAG */, 0,
                                       s_mt_prev, (size_t)s_mt_prev_cnt);
        }
    }
}

static touch_gesture_fn s_edge_swipe_cb = NULL;

void touch_input_set_gesture_cb(touch_gesture_fn cb) { (void)cb; }
void touch_input_set_edge_swipe_cb(touch_gesture_fn cb) { s_edge_swipe_cb = cb; }
void rpi_touch_fire_edge_swipe(void)
{
    if (s_edge_swipe_cb) s_edge_swipe_cb();
}
void touch_input_lvgl_read(uint16_t *out_x, uint16_t *out_y, bool *out_pressed)
{
    if (out_x) *out_x = 0;
    if (out_y) *out_y = 0;
    if (out_pressed) *out_pressed = false;
}
void touch_input_inject(uint16_t x, uint16_t y, bool pressed, uint32_t hold_ms)
{
    (void)x; (void)y; (void)pressed; (void)hold_ms;
}
void touch_input_inject_clear(void) {}

/* Mic capture stub (Pi 3A+ has no built-in microphone; USB mic can be wired via ALSA later). */
esp_err_t mic_capture_start(mic_pcm_cb_t cb, void *ctx)
{
    (void)cb; (void)ctx;
    return ESP_ERR_NOT_SUPPORTED;
}
void mic_capture_stop(void) {}
bool mic_capture_is_running(void) { return false; }
