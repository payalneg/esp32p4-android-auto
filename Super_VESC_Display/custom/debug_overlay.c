#include "debug_overlay.h"
#include "settings_wrapper.h"
#include "lvgl.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#if defined(LV_REALDEVICE) || defined(RPI3A_PORT)
#include "pal_mem.h"
#include "pal_time.h"
#endif

/* Counts only completed UI refreshes or submitted video frames, never timer ticks.
 * Separate counters avoid carrying dashboard FPS over into Android Auto. */
static _Atomic uint32_t ui_frames, video_frames;
void debug_overlay_note_ui_frame(void) { atomic_fetch_add_explicit(&ui_frames, 1, memory_order_relaxed); }
void debug_overlay_note_video_frame(void) { atomic_fetch_add_explicit(&video_frames, 1, memory_order_relaxed); }

typedef struct {
    uint32_t last_ms, last_frames;
    bool initialized;
    char fps[DEBUG_OVERLAY_LINE_LEN], ram[DEBUG_OVERLAY_LINE_LEN];
} sample_t;
static sample_t ui_sample, video_sample;
static lv_obj_t *label;

static uint32_t now_ms(void)
{
#if defined(LV_REALDEVICE) || defined(RPI3A_PORT)
    return (uint32_t)(pal_time_us() / 1000);
#else
    return lv_tick_get();
#endif
}
static void sample(sample_t *s, uint32_t frames)
{
    uint32_t now = now_ms();
    uint32_t dt = now - s->last_ms;
    if (s->initialized && dt < 1000u) return;
    unsigned fps = s->initialized ? (unsigned)((uint64_t)(frames - s->last_frames) * 1000u / dt) : 0u;
    s->initialized = true;
    s->last_ms = now;
    s->last_frames = frames;
    snprintf(s->fps, sizeof(s->fps), "FPS: %u", fps);
#if defined(LV_REALDEVICE) || defined(RPI3A_PORT)
    size_t available = pal_available_ram_bytes();
#else
    size_t available = SIZE_MAX;
#endif
    if (available == SIZE_MAX) snprintf(s->ram, sizeof(s->ram), "RAM: n/a");
    else {
        unsigned tenths = (unsigned)((uint64_t)available * 10u / (1024u * 1024u));
        snprintf(s->ram, sizeof(s->ram), "RAM: %u.%u MiB", tenths / 10u, tenths % 10u);
    }
}

bool debug_overlay_video_text(char fps[DEBUG_OVERLAY_LINE_LEN], char ram[DEBUG_OVERLAY_LINE_LEN])
{
    if (!settings_wrapper_get_show_fps()) { video_sample.initialized = false; return false; }
    sample(&video_sample, atomic_load_explicit(&video_frames, memory_order_relaxed));
    memcpy(fps, video_sample.fps, DEBUG_OVERLAY_LINE_LEN);
    memcpy(ram, video_sample.ram, DEBUG_OVERLAY_LINE_LEN);
    return true;
}

/* Optional Linux hook refreshes the last clean video frame when stream is idle. */
__attribute__((weak)) void debug_overlay_refresh_projection(void) {}

static void ui_tick(lv_timer_t *timer)
{
    (void)timer;
    if (!settings_wrapper_get_show_fps()) {
        ui_sample.initialized = false;
        if (label) lv_obj_add_flag(label, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    sample(&ui_sample, atomic_load_explicit(&ui_frames, memory_order_relaxed));
    char text[2 * DEBUG_OVERLAY_LINE_LEN + 2];
    snprintf(text, sizeof(text), "%s\n%s", ui_sample.fps, ui_sample.ram);
    if (strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_HIDDEN);
    debug_overlay_refresh_projection();
}

void debug_overlay_init(void)
{
    if (label) return;
    label = lv_label_create(lv_layer_top());
    lv_obj_remove_style_all(label);
    lv_obj_set_size(label, DEBUG_OVERLAY_W, DEBUG_OVERLAY_H);
    lv_obj_align(label, LV_ALIGN_TOP_LEFT, DEBUG_OVERLAY_X, DEBUG_OVERLAY_Y);
    lv_obj_set_style_bg_color(label, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(label, DEBUG_OVERLAY_ALPHA, 0);
    lv_obj_set_style_pad_all(label, DEBUG_OVERLAY_PAD, 0);
    lv_obj_set_style_text_color(label, lv_color_white(), 0);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(label, LV_OBJ_FLAG_HIDDEN);
    lv_timer_create(ui_tick, 1000, NULL);
    ui_tick(NULL);
}
