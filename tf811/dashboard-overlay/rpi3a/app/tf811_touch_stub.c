#include "touch_input.h"
#include "mic_capture.h"
#include "pal_time.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static pthread_mutex_t s_mtx = PTHREAD_MUTEX_INITIALIZER;
static touch_send_fn   s_aa_cb = NULL;
static void           *s_aa_ctx = NULL;
static volatile touch_mode_t s_mode = TOUCH_MODE_LVGL;
static bool            s_aa_pressed = false;

esp_err_t touch_input_start(touch_send_fn cb, void *ctx)
{
    pthread_mutex_lock(&s_mtx);
    s_aa_cb  = cb;
    s_aa_ctx = ctx;
    pthread_mutex_unlock(&s_mtx);
    return ESP_OK;
}

void touch_input_stop(void)
{
    pthread_mutex_lock(&s_mtx);
    s_aa_cb  = NULL;
    s_aa_ctx = NULL;
    s_aa_pressed = false;
    pthread_mutex_unlock(&s_mtx);
}

void touch_input_set_mode(touch_mode_t mode)
{
    (void)mode; s_mode = TOUCH_MODE_LVGL;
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
void rpi_touch_forward_mt_to_aa(const uint16_t *xs, const uint16_t *ys, const uint8_t *ids, int count) {(void)xs;(void)ys;(void)ids;(void)count;}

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
