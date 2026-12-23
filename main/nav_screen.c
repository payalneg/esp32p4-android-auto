#include "nav_screen.h"
#include "ui_geom.h"

#include "nav_map.h"
#include "nav_route.h"
#include "nav_style.h"

#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "esp_cache.h"
#include "esp_private/esp_cache_private.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "dev_settings.h"
#include "fonts/aabridge_fonts.h"
#include "speed_sensor.h"
#include "vesc_battery_calc.h"
#include "vesc_can/vesc_rt_data.h"
#include "vesc_can/vesc_lisp_panel.h"

static const char *TAG = "nav_screen";

static void set_hidden(lv_obj_t *obj, bool hidden)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) == hidden) return;
    if (hidden) lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

/* Poll committed frames often enough to preserve the composer's 60 ms cadence. */
#define TICK_PERIOD_MS 25

/* Retired map pixels remain busy until LVGL's refresh-complete callback.
 * Timer ticks are not completion signals: a slow refresh delays them too. */

static lv_obj_t *s_screen;
static lv_obj_t *s_img;
/* Upright names over the turning map. One label object per slot, reused: the
 * vector tiles publish at most NAV_MAP_LABELS_MAX at a time. */
static lv_obj_t *s_label_layer;
static lv_obj_t *s_label_obj[NAV_MAP_LABELS_MAX];
static int16_t   s_label_w[NAV_MAP_LABELS_MAX];
static int16_t   s_label_h[NAV_MAP_LABELS_MAX];
/* Last placed position & angle, so the 40 Hz tick only moves what moved. */
static int16_t   s_label_px[NAV_MAP_LABELS_MAX];
static int16_t   s_label_py[NAV_MAP_LABELS_MAX];
static int16_t   s_label_angle[NAV_MAP_LABELS_MAX];
static lv_obj_t *s_status_box;
static lv_obj_t *s_status_lbl;
static lv_obj_t *s_speed_row;
static lv_obj_t *s_speed_lbl;
static lv_obj_t *s_speed_unit;
static lv_obj_t *s_batt_lbl;
static lv_obj_t *s_batt_unit;
/* The plate the charge is drawn on; the GPS button is hung off its top. */
static lv_obj_t *s_batt_row;
/* The phone's own charge, reported by the app. Kept apart from the bike pack
 * on the right: one is in a pocket, the other is under the seat. Written by
 * the BLE task, drained on the LVGL tick like the search hits. */
static lv_obj_t *s_phone_batt_box;
static lv_obj_t *s_phone_batt_lbl;
static atomic_int  s_phone_batt_pct;   /* -1 = the phone has not said yet */
static atomic_bool s_phone_batt_chg;
static atomic_bool s_phone_batt_dirty;
static lv_obj_t *s_cc_img;
static lv_obj_t *s_turn_box;
static lv_obj_t *s_turn_arrow;
static lv_obj_t *s_turn_dist;
static lv_obj_t *s_turn_unit;
static lv_obj_t *s_remain_lbl;
static nav_screen_dest_cb_t s_dest_cb;
static nav_screen_zoom_cb_t s_zoom_cb;
static nav_screen_pan_cb_t  s_pan_cb;
static nav_screen_look_cb_t s_look_cb;
static int16_t s_drag_dx, s_drag_dy;
/* Which layout the letters are in; the button beside the field says the
 * other one, because that is what pressing it gets you. */
static bool s_kb_cyrillic;
static lv_obj_t *s_lang_lbl;

/* Shown only while the map has been dragged off the rider. */
static lv_obj_t *s_recentre_btn;
/* Set when the map becomes the screen being looked at, acted on by the
 * LVGL tick: coming back to the map means "where am I". */
static atomic_bool s_recentre_req;
/* Battery stack and the GPS button need layout when visibility changes. */
static bool s_battery_stack_placed;
static nav_screen_search_cb_t s_search_cb;

/* Typing on the panel. The keyboard and the results live in one overlay that
 * covers the map; the map keeps composing underneath, which costs nothing and
 * means closing the overlay never shows a stale frame. */
static lv_obj_t *s_find_box;
static lv_obj_t *s_find_ta;
static lv_obj_t *s_find_kb;
static lv_obj_t *s_find_list;
static lv_obj_t *s_find_hint;
static lv_timer_t *s_query_timer;
static lv_timer_t *s_answer_timer;

/* What the phone last found. Written by the BLE worker, drained on the LVGL
 * tick — nothing here may touch LVGL from another task. */
static nav_search_hit_t s_hits[NAV_SEARCH_MAX];
static atomic_int  s_nhits;
static atomic_bool s_hits_fresh;
static lv_obj_t *s_rot_lbl;
static lv_obj_t *s_btn_rot;
static lv_obj_t *s_btn_find, *s_find_lbl;
static lv_obj_t *s_btn_zoom[2], *s_zoom_bar[3];
static lv_obj_t *s_style_btn, *s_style_lbl;
static lv_obj_t *s_recentre_lbl;
static lv_obj_t *s_btn_find_x, *s_find_x_lbl;
static lv_obj_t *s_btn_num, *s_num_lbl;
static lv_obj_t *s_btn_lang;
static nav_screen_heading_cb_t s_heading_cb;
static nav_screen_style_cb_t s_style_cb;
static atomic_bool s_style_dirty;
/* -1 follows GPS, otherwise the fixed camera heading the rider stepped to. */
static int s_heading_step = -1;
static int s_batt_style_known = -1;
static int s_guide_off_route = -1;
static lv_timer_t *s_tick;

/* What the panel actually is, read from LVGL once the screen is built.
 *
 * The header's NAV_SCREEN_W/H are the P4 head units and nothing else; the
 * 480x480 board would have had two 768000-byte buffers for a 460800-byte
 * panel — 600 KB of PSRAM spent on ground that is not on the screen. Taken
 * from the display rather than the BSP because the P4 scans its panel
 * portrait and the adapter rotates it, so the BSP's own numbers arrive the
 * wrong way round. */
static int s_scr_w = NAV_SCREEN_W;
static int s_scr_h = NAV_SCREEN_H;

static uint16_t *s_fb[2];
static size_t    s_fb_bytes;
static int       s_front;          /* index of the buffer lv_img points at */
static lv_img_dsc_t s_dsc;

/* Pending goes worker -> LVGL; retired_busy goes LVGL -> worker and is
 * released only after the refresh no longer reads the retired map pixels. */
static atomic_bool s_pending;
static atomic_bool s_retired_busy;

static atomic_bool s_active;
static atomic_bool s_phone;
static atomic_bool s_streaming;

static atomic_uint s_frames;
static _Atomic int64_t s_last_frame_us;

/* Text currently on the placeholder, so a tick that changes nothing does not
 * touch LVGL at all. */
static const char *s_status_text;
static _Atomic(const char *) s_activity;
static _Atomic int64_t s_activity_until_us;
static _Atomic int64_t s_last_position_us;
static atomic_bool s_map_missing;

void nav_screen_set_map_coverage(int have, int wanted)
{
    atomic_store(&s_map_missing, wanted > 0 && have < wanted);
}

void nav_screen_set_activity(const char *text)
{
    atomic_store(&s_activity, text);
    atomic_store(&s_activity_until_us, esp_timer_get_time() + 1200000);
}

void nav_screen_position_received(void)
{
    atomic_store(&s_last_position_us, esp_timer_get_time());
}

/* The same two readouts Android Auto gets painted over its video, in the same
 * typeface: Antonio 64 for the number, Antonio 22 for the unit. Over there
 * aa_overlay.c has to draw glyphs into the framebuffer by hand because AA
 * bypasses LVGL; the map is an ordinary LVGL image, so ordinary labels do it.
 *
 * The plate behind each readout replaces the halo the hand-drawn version
 * uses — the ground under it is anything from a pale road to a dark park. */
extern const lv_font_t lv_font_Antonio_Regular_64;
extern const lv_font_t lv_font_Antonio_Regular_22;
LV_IMG_DECLARE(_cruise_control_alpha_38x38);

#define HUD_PLATE   0x101418
/* How long the "go here?" prompt waits for an answer. */
#define CC_COLOUR   0x33FF66

/* A transparent row that lays its children out left to right, so a readout is
 * just "big number" + "small unit" without any arithmetic. */
static lv_obj_t *hud_row_create(lv_obj_t *parent, lv_align_t align, int x, int y)
{
    const nav_style_palette_t *st = nav_style_palette();
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_align(row, align, x, y);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_color(row, lv_color_hex(st->hud_plate), 0);
    lv_obj_set_style_bg_opa(row, (lv_opa_t)st->hud_opa_plate, 0);
    lv_obj_set_style_radius(row, st->hud_radius, 0);
    lv_obj_set_style_border_width(row, st->hud_border_w, 0);
    if (st->hud_border_w) {
        lv_obj_set_style_border_color(row, lv_color_hex(st->hud_border), 0);
    }
    lv_obj_set_style_pad_hor(row, 10, 0);
    /* The grey has to clear the glyphs, not sit on them: Antonio's digits
     * reach the top of their line box, so a two-pixel pad looked like the
     * plate had been cut off. */
    lv_obj_set_style_pad_ver(row, 8, 0);
    lv_obj_set_style_pad_column(row, 6, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    return row;
}

static lv_obj_t *hud_text(lv_obj_t *row, const lv_font_t *font, uint32_t colour)
{
    lv_obj_t *lbl = lv_label_create(row);
    lv_obj_set_style_text_color(lbl, lv_color_hex(colour), 0);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_label_set_text(lbl, "");
    return lbl;
}

/* Speed and charge, read the way aa_overlay.c reads them: straight from the
 * VESC RT poller rather than the cockpit cache, honouring the BLE wheel
 * sensor choice and the km/miles toggle, with cruise from the LISP panel. */
static void refresh_hud(void)
{
    if (!s_speed_lbl || !s_batt_lbl) return;

    const bool ble_src = speed_source_is_ble();
    float kmh = ble_src ? speed_sensor_get_kmh() : 0.0f;
    bool batt_known = false;
    int batt = 0;
    const bool rt_fresh = vesc_rt_data_is_fresh();
    const vesc_setup_values_t *rt = rt_fresh ? vesc_rt_data_get_latest() : NULL;
    if (rt && !ble_src) kmh = vesc_rt_data_get_speed_kmh();
    /* A JK-BMS feeds this HUD independently of the VESC, so ask it even when
     * the ESC is silent. No fresh reading -> "N/A", not a stale number. */
    if (rt_fresh || settings_get_battery_calc_mode() == BATTERY_CALC_MODE_BMS) {
        const float pct = battery_calc_display_percentage(
            rt ? rt->battery_level : 0.0f,
            rt ? rt->amp_hours : 0.0f,
            rt ? rt->amp_hours_charged : 0.0f);
        if (isfinite(pct)) {
            batt = (int)(pct + 0.5f);
            if (batt < 0) batt = 0;
            if (batt > 99) batt = 99;
            batt_known = true;
        }
    }
    if (kmh < 0) kmh = -kmh;
    const bool imperial = settings_get_use_imperial();
    if (imperial) kmh *= 0.621371f;
    int shown = (int)(kmh + 0.5f);
    if (shown < 0) shown = 0;
    if (shown > 999) shown = 999;

    char buf[16];
    snprintf(buf, sizeof buf, "%d", shown);
    if (strcmp(buf, lv_label_get_text(s_speed_lbl)) != 0) {
        lv_label_set_text(s_speed_lbl, buf);
    }
    const char *unit = imperial ? "MPH" : "KM/H";
    if (strcmp(unit, lv_label_get_text(s_speed_unit)) != 0) {
        lv_label_set_text(s_speed_unit, unit);
    }

    if (!batt_known) snprintf(buf, sizeof buf, "N/A");
    else             snprintf(buf, sizeof buf, "%d", batt);
    if (strcmp(buf, lv_label_get_text(s_batt_lbl)) != 0) {
        lv_label_set_text(s_batt_lbl, buf);
    }
    /* LVGL refreshes style/layout even when a setter receives the same value.
     * Doing this every 25 ms kept repainting the HUD over a parked map. */
    const nav_style_palette_t *st = nav_style_palette();
    if (s_batt_style_known != (int)batt_known) {
        s_batt_style_known = (int)batt_known;
        /* Antonio 64 is digit-subsetted; N/A needs a full-ASCII face. */
        lv_obj_set_style_text_font(s_batt_lbl,
                                   batt_known ? &lv_font_Antonio_Regular_64
                                              : &lv_font_montserrat_48, 0);
        lv_obj_set_style_text_color(s_batt_lbl,
                                    lv_color_hex(batt_known ? st->hud_ink : st->hud_dim), 0);
    }
    if (s_batt_unit) {
        if (batt_known) set_hidden(s_batt_unit, false);
        else            set_hidden(s_batt_unit, true);
    }

    /* Cruise comes from the LISP dash packet, which has its own pump — it can
     * report cruise while an RT poll has just gapped. */
    vlp_dash_t dash;
    const bool cc = vesc_lisp_panel_get_dash(&dash) && dash.cruise_active;
    if (s_cc_img) {
        if (cc) set_hidden(s_cc_img, false);
        else    set_hidden(s_cc_img, true);
    }
}

/* The phone's charge is secondary to both the bike pack and the turn cue. */
static void refresh_phone_battery(void)
{
    if (!s_phone_batt_box || !s_phone_batt_lbl) return;
    const int pct = atomic_load(&s_phone_batt_pct);
    const bool known = pct >= 0 && pct <= 100;
    const bool hidden = lv_obj_has_flag(s_phone_batt_box, LV_OBJ_FLAG_HIDDEN);
    if (known == hidden) s_battery_stack_placed = false;
    set_hidden(s_phone_batt_box, !known);
    if (!known) return;
    char buf[24];
    if (atomic_load(&s_phone_batt_chg)) {
        snprintf(buf, sizeof buf, "PHONE %d%% +", pct);
    } else {
        snprintf(buf, sizeof buf, "PHONE %d%%", pct);
    }
    if (strcmp(buf, lv_label_get_text(s_phone_batt_lbl)) != 0) {
        lv_label_set_text(s_phone_batt_lbl, buf);
    }
    const nav_style_palette_t *st = nav_style_palette();
    lv_obj_set_style_text_color(s_phone_batt_lbl,
                                lv_color_hex(pct <= 15 ? st->hud_warn : st->hud_ink), 0);
}

/* Turn arrows as line segments rather than glyphs: no font here carries them,
 * and a canvas per frame would be wasteful when the shape only changes at a
 * turn. Coordinates sit in a 60x60 box with up meaning straight on.
 *
 * The head is traced — out to the tip, back, out again — because lv_line
 * draws a single polyline. Retraced segments land on themselves in the same
 * colour, so they cost nothing to look at. */
typedef struct { uint8_t n; lv_point_t p[7]; } arrow_t;

static const arrow_t k_arrows[NAV_TURN_COUNT] = {
    [NAV_TURN_STRAIGHT]    = { 5, { {30,58}, {30,8},  {18,22}, {30,8},  {42,22} } },
    [NAV_TURN_SLIGHT_LEFT] = { 6, { {38,58}, {38,32}, {14,10}, {14,26}, {14,10}, {30,10} } },
    [NAV_TURN_SLIGHT_RIGHT]= { 6, { {22,58}, {22,32}, {46,10}, {46,26}, {46,10}, {30,10} } },
    [NAV_TURN_LEFT]        = { 6, { {36,58}, {36,28}, {8,28},  {22,14}, {8,28},  {22,42} } },
    [NAV_TURN_RIGHT]       = { 6, { {24,58}, {24,28}, {52,28}, {38,14}, {52,28}, {38,42} } },
    [NAV_TURN_SHARP_LEFT]  = { 6, { {38,58}, {38,24}, {14,40}, {12,24}, {14,40}, {30,46} } },
    [NAV_TURN_SHARP_RIGHT] = { 6, { {22,58}, {22,24}, {46,40}, {48,24}, {46,40}, {30,46} } },
    [NAV_TURN_UTURN]       = { 7, { {42,58}, {42,26}, {30,14}, {18,26}, {18,46}, {8,34}, {28,34} } },
    /* Arrival: a flag, not an arrow. */
    [NAV_TURN_ARRIVE]      = { 5, { {20,58}, {20,10}, {46,18}, {20,26}, {20,10} } },
};

static void set_arrow(nav_turn_t t)
{
    static nav_turn_t shown = NAV_TURN_COUNT;
    if (t >= NAV_TURN_COUNT || t == shown) return;
    shown = t;
    lv_line_set_points(s_turn_arrow, k_arrows[t].p, k_arrows[t].n);
}

/* ---- typing an address on the panel ---- */

#define FIND_DEBOUNCE_MS 600
#define FIND_MIN_CHARS   3
/* How long to wait for the phone before saying so. Long enough for a slow
 * link and a big index, short enough that a rider is not left reading
 * "Looking..." at a phone that never answered — which is what a stolen
 * bridge binding looked like from up here. */
#define FIND_ANSWER_MS   7000

static void answer_timeout_cb(lv_timer_t *t)
{
    (void)t;
    s_answer_timer = NULL;      /* one-shot */
    if (!s_find_hint) return;
    lv_label_set_text(s_find_hint, "No answer from the phone");
    set_hidden(s_find_hint, false);
}

static void find_close(void)
{
    if (s_query_timer) {
        lv_timer_del(s_query_timer);
        s_query_timer = NULL;
    }
    if (s_answer_timer) {
        lv_timer_del(s_answer_timer);
        s_answer_timer = NULL;
    }
    if (s_find_box) set_hidden(s_find_box, true);
}

/* Ask the phone. It owns the offline search index that came with its map, so
 * this works with no signal — which is most of the point of typing here
 * rather than on the phone. */
static void send_query(lv_timer_t *t)
{
    (void)t;
    s_query_timer = NULL;    /* one-shot */
    if (!s_find_ta || !s_search_cb) return;
    const char *q = lv_textarea_get_text(s_find_ta);
    if (!q || strlen(q) < FIND_MIN_CHARS) return;
    if (s_find_hint) {
        lv_label_set_text(s_find_hint, "Looking...");
        set_hidden(s_find_hint, false);
    }
    if (s_answer_timer) lv_timer_del(s_answer_timer);
    s_answer_timer = lv_timer_create(answer_timeout_cb, FIND_ANSWER_MS, NULL);
    lv_timer_set_repeat_count(s_answer_timer, 1);
    s_search_cb(q);
}

static void query_changed_cb(lv_event_t *e)
{
    (void)e;
    /* Back under the minimum: whatever the last answer was, it is not about
     * what is in the box now. */
    const char *typed = lv_textarea_get_text(s_find_ta);
    if (s_find_hint && (!typed || strlen(typed) < FIND_MIN_CHARS)) {
        lv_obj_clean(s_find_list);
        atomic_store(&s_nhits, 0);
        lv_label_set_text(s_find_hint, "Type a street or a place");
        set_hidden(s_find_hint, false);
    }
    if (s_query_timer) lv_timer_del(s_query_timer);
    s_query_timer = lv_timer_create(send_query, FIND_DEBOUNCE_MS, NULL);
    lv_timer_set_repeat_count(s_query_timer, 1);
}

/* Enter on the keyboard: do not wait out the debounce. */
static void query_ready_cb(lv_event_t *e)
{
    (void)e;
    if (s_query_timer) {
        lv_timer_del(s_query_timer);
        s_query_timer = NULL;
    }
    send_query(NULL);
}

static void find_open_cb(lv_event_t *e)
{
    (void)e;
    if (!s_find_box) return;
    lv_textarea_set_text(s_find_ta, "");
    lv_obj_clean(s_find_list);
    lv_label_set_text(s_find_hint, "Type a street or a place");
    set_hidden(s_find_hint, false);
    set_hidden(s_find_box, false);
    lv_obj_move_foreground(s_find_box);   /* over the zoom buttons */
    /* Letters again, whatever it was last time. The number pad sticking
     * around was caught by a soak: every search after one coordinate lookup
     * typed digits into a box expecting a street name, so nothing was ever
     * sent and the panel just sat there. */
    lv_keyboard_set_mode(s_find_kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_keyboard_set_textarea(s_find_kb, s_find_ta);
}

static void find_close_cb(lv_event_t *e) { (void)e; find_close(); }

/* Digits with a decimal point, for typing a pair of coordinates; pressing it
 * again goes back to letters. */
static void num_mode_cb(lv_event_t *e)
{
    (void)e;
    if (!s_find_kb) return;
    const lv_keyboard_mode_t m = lv_keyboard_get_mode(s_find_kb);
    lv_keyboard_set_mode(s_find_kb, m == LV_KEYBOARD_MODE_NUMBER
                                        ? (s_kb_cyrillic
                                               ? LV_KEYBOARD_MODE_USER_1
                                               : LV_KEYBOARD_MODE_TEXT_LOWER)
                                        : LV_KEYBOARD_MODE_NUMBER);
}

/* One of the results. Straight down the same path as a tap on the map: the
 * phone is told where to go and does the routing. */
static void hit_pressed_cb(lv_event_t *e)
{
    const int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= atomic_load(&s_nhits)) return;
    const int32_t lat_e7 = s_hits[idx].lat_e7, lon_e7 = s_hits[idx].lon_e7;
    find_close();
    if (s_dest_cb) s_dest_cb(lat_e7, lon_e7);
}

/* Rebuild the list from what the worker left us. LVGL task only. */
static void refresh_results(void)
{
    if (!s_find_list || !atomic_exchange(&s_hits_fresh, false)) return;
    if (s_answer_timer) {
        lv_timer_del(s_answer_timer);
        s_answer_timer = NULL;
    }
    lv_obj_clean(s_find_list);
    const int n = atomic_load(&s_nhits);
    if (n <= 0) {
        lv_label_set_text(s_find_hint, "Nothing found");
        set_hidden(s_find_hint, false);
        return;
    }
    set_hidden(s_find_hint, true);
    const nav_style_palette_t *st = nav_style_palette();
    for (int i = 0; i < n; i++) {
        lv_obj_t *b = lv_btn_create(s_find_list);
        lv_obj_set_size(b, lv_pct(100), 46);
        lv_obj_set_style_bg_color(b, lv_color_hex(st->hud_button), 0);
        lv_obj_set_style_bg_opa(b, (lv_opa_t)st->hud_opa_btn, 0);
        lv_obj_set_style_radius(b, st->hud_radius_btn, 0);
        lv_obj_set_style_border_width(b, st->hud_border_w, 0);
        if (st->hud_border_w) {
            lv_obj_set_style_border_color(b, lv_color_hex(st->hud_border), 0);
        }
        lv_obj_add_event_cb(b, hit_pressed_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_width(l, lv_pct(100));
        lv_obj_set_style_text_font(l, &aabridge_font_24, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(st->hud_ink), 0);
        lv_label_set_text(l, s_hits[i].name);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    }
}

/* Zoom, on the panel itself. The rider is the one looking at the map, so the
 * buttons change what is drawn immediately and the phone is told afterwards —
 * it is the only one that can fetch tiles for the new level. */
static void zoom_step(int delta)
{
    nav_map_view_t v;
    nav_map_get_view(&v);
    int z = (v.valid ? v.zoom : NAV_ZOOM_MAX - 1) + delta;
    if (z < NAV_ZOOM_MIN) z = NAV_ZOOM_MIN;
    if (z > NAV_ZOOM_MAX) z = NAV_ZOOM_MAX;
    if (s_zoom_cb) s_zoom_cb((uint8_t)z, (int8_t)delta);
}

static void zoom_in_cb(lv_event_t *e)  { (void)e; zoom_step(+1); }
static void zoom_out_cb(lv_event_t *e) { (void)e; zoom_step(-1); }

/* Camera: heading-up, or the original north-up view.
 *
 * Heading-up is what the phone drives and what the route wants; north-up is
 * the "original" map the rider can fall back to when a rotating raster (whose
 * place names are baked into the picture) is harder to read. Two states, one
 * button: AUTO follows GPS, NORTH pins the camera at 0 degrees. */
static void refresh_heading(void)
{
    const int ov = nav_map_heading_override();
    if (ov != s_heading_step) s_heading_step = ov;
    if (!s_rot_lbl) return;
    const char *text = s_heading_step < 0 ? "AUTO"
                     : (s_heading_step == 0 ? "NORTH" : "FIX");
    if (strcmp(text, lv_label_get_text(s_rot_lbl)) != 0) {
        lv_label_set_text(s_rot_lbl, text);
    }
}

static void rotate_cb(lv_event_t *e)
{
    (void)e;
    /* AUTO <-> NORTH. The 30-degree steps are gone: they were a bench tool,
     * and on a raster map every intermediate angle turns the place names
     * with it. */
    s_heading_step = s_heading_step < 0 ? 0 : -1;
    nav_map_set_heading_override(s_heading_step);
    refresh_heading();
    if (s_heading_cb) s_heading_cb(s_heading_step);
}

/* ---- the second layout ----
 *
 * LVGL decides what a key does by comparing its text with LV_SYMBOL_*, so
 * backspace, enter and hide have to stay those glyphs — they live in the
 * FontAwesome range, which our subsetted font has none of, while Montserrat
 * has no Cyrillic. One font cannot draw both rows, so the keyboard gets a
 * copy of our font with Montserrat behind it as a fallback: letters come from
 * ours, the four symbols from theirs. */
/* LVGL keeps this one to itself (lv_keyboard.c); the ctrl flags macro is in
 * the header, this is not. */
#define KB_BTN(width) (LV_BTNMATRIX_CTRL_POPOVER | (width))

static const char *const kb_map_ru[] = {
    "1#", "й", "ц", "у", "к", "е", "н", "г", "ш", "щ", "з", LV_SYMBOL_BACKSPACE, "\n",
    "ABC", "ф", "ы", "в", "а", "п", "р", "о", "л", "д", "ж", LV_SYMBOL_NEW_LINE, "\n",
    "х", "э", "я", "ч", "с", "м", "и", "т", "ь", "б", "ю", "ъ", "\n",
    LV_SYMBOL_KEYBOARD, LV_SYMBOL_LEFT, " ", LV_SYMBOL_RIGHT, LV_SYMBOL_OK, ""
};

static const lv_btnmatrix_ctrl_t kb_ctrl_ru[] = {
    LV_KEYBOARD_CTRL_BTN_FLAGS | 5, KB_BTN(4), KB_BTN(4), KB_BTN(4), KB_BTN(4), KB_BTN(4), KB_BTN(4), KB_BTN(4), KB_BTN(4), KB_BTN(4), KB_BTN(4), LV_BTNMATRIX_CTRL_CHECKED | 7,
    LV_KEYBOARD_CTRL_BTN_FLAGS | 6, KB_BTN(3), KB_BTN(3), KB_BTN(3), KB_BTN(3), KB_BTN(3), KB_BTN(3), KB_BTN(3), KB_BTN(3), KB_BTN(3), LV_BTNMATRIX_CTRL_CHECKED | 7,
    KB_BTN(1), KB_BTN(1), KB_BTN(1), KB_BTN(1), KB_BTN(1), KB_BTN(1), KB_BTN(1), KB_BTN(1), KB_BTN(1), KB_BTN(1), KB_BTN(1), KB_BTN(1),
    LV_KEYBOARD_CTRL_BTN_FLAGS | 2, LV_BTNMATRIX_CTRL_CHECKED | 2, 6, LV_BTNMATRIX_CTRL_CHECKED | 2, LV_KEYBOARD_CTRL_BTN_FLAGS | 2
};

/* Our font, with Montserrat behind it for the glyphs it does not carry. */
static lv_font_t s_kb_font;

static void lang_mode_cb(lv_event_t *e)
{
    (void)e;
    if (!s_find_kb) return;
    /* Read the keyboard rather than a flag: its own "ABC" key can walk out of
     * the Cyrillic layer behind our back. */
    s_kb_cyrillic = lv_keyboard_get_mode(s_find_kb) != LV_KEYBOARD_MODE_USER_1;
    lv_keyboard_set_mode(s_find_kb, s_kb_cyrillic ? LV_KEYBOARD_MODE_USER_1
                                                  : LV_KEYBOARD_MODE_TEXT_LOWER);
    /* The button says where it takes you, not where you are. */
    if (s_lang_lbl) lv_label_set_text(s_lang_lbl, s_kb_cyrillic ? "ABC" : "АБВ");
}

/* ---- dragging the map ----
 *
 * Tapping the map used to offer the spot as a destination, which fought with
 * dragging and went off in a pocket; an address typed on the panel is the way
 * to pick somewhere now, and the touch is the map's own.
 *
 * The phone is told where we ended up, not where we are passing through: one
 * message per drag, on release. It sends tiles around the rider otherwise,
 * and a view dragged past what it has already sent would stay blank. */
static void map_drag_cb(lv_event_t *e)
{
    (void)e;
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) return;
    lv_point_t v;
    lv_indev_get_vect(indev, &v);
    if (v.x == 0 && v.y == 0) return;
    nav_map_pan(v.x, v.y);
    s_drag_dx = (int16_t)(s_drag_dx + v.x);
    s_drag_dy = (int16_t)(s_drag_dy + v.y);
    if (s_pan_cb && (abs(s_drag_dx) + abs(s_drag_dy) >= 24)) {
        s_pan_cb(s_drag_dx, s_drag_dy);
        s_drag_dx = 0;
        s_drag_dy = 0;
    }
    if (s_recentre_btn) set_hidden(s_recentre_btn, false);
}

static void map_released_cb(lv_event_t *e)
{
    (void)e;
    if (s_pan_cb && (s_drag_dx != 0 || s_drag_dy != 0)) {
        s_pan_cb(s_drag_dx, s_drag_dy);
        s_drag_dx = 0;
        s_drag_dy = 0;
    }
    if (!nav_map_is_panned() || !s_look_cb) return;
    int32_t lat_e7 = 0, lon_e7 = 0;
    nav_map_get_centre(&lat_e7, &lon_e7);
    s_look_cb(false, lat_e7, lon_e7);
}

static void recentre_cb(lv_event_t *e)
{
    (void)e;
    nav_map_pan_reset();
    if (s_recentre_btn) set_hidden(s_recentre_btn, true);
    if (s_look_cb) s_look_cb(true, 0, 0);
}

/* The turn plate and the remaining-distance line, from whatever the phone
 * last said. Hidden when there is no route — the map alone is the whole
 * screen then. */
static void refresh_guide(void)
{
    if (!s_turn_box) return;
    nav_guide_t g;
    nav_route_get_guide(&g);
    if (!g.valid || nav_route_count() < 2) {
        set_hidden(s_turn_box, true);
        set_hidden(s_remain_lbl, true);
        return;
    }
    set_hidden(s_turn_box, false);
    set_hidden(s_remain_lbl, false);

    /* Off the route is the one state worth shouting about. */
    if (s_guide_off_route != (int)g.off_route) {
        s_guide_off_route = (int)g.off_route;
        const nav_style_palette_t *st = nav_style_palette();
        lv_obj_set_style_bg_color(s_turn_box,
                                  lv_color_hex(g.off_route ? st->hud_off : st->hud_plate), 0);
        lv_obj_set_style_bg_opa(s_turn_box,
                                (lv_opa_t)(g.off_route ? st->hud_opa_off : st->hud_opa_btn), 0);
    }

    char buf[32];
    set_arrow(g.turn);
    const char *unit;
    if (g.dist_m < 1000) {
        snprintf(buf, sizeof buf, "%u", (unsigned)g.dist_m);
        unit = "M";
    } else {
        snprintf(buf, sizeof buf, "%.1f", g.dist_m / 1000.0);
        unit = "KM";
    }
    if (strcmp(buf, lv_label_get_text(s_turn_dist)) != 0) {
        lv_label_set_text(s_turn_dist, buf);
    }
    if (strcmp(unit, lv_label_get_text(s_turn_unit)) != 0) {
        lv_label_set_text(s_turn_unit, unit);
    }

    const unsigned mins = (g.remaining_s + 30) / 60;
    snprintf(buf, sizeof buf, "%.1f km  |  %u min",
             g.remaining_m / 1000.0, mins);
    if (strcmp(buf, lv_label_get_text(s_remain_lbl)) != 0) {
        lv_label_set_text(s_remain_lbl, buf);
    }

    /* Hang what is left of the ride off the bottom of the turn plate rather
     * than at a fixed y. The plate grows with its own contents — the distance
     * is set in 64 px digits, and "500 M" is taller than the 82 px the fixed
     * offset assumed — so the two overlapped as soon as a turn came close. */
    lv_obj_update_layout(s_turn_box);
    /* align_to always sets LV_STYLE_ALIGN in LVGL 8, even at the same
     * position. Calling it on every 25 ms tick invalidates the plate and
     * steals render time from the map. Both objects share the screen parent. */
    const lv_coord_t remain_x = lv_obj_get_x(s_turn_box) + 4;
    const lv_coord_t remain_y = lv_obj_get_y(s_turn_box) +
                                lv_obj_get_height(s_turn_box) + 8;
    if (lv_obj_get_x(s_remain_lbl) != remain_x ||
        lv_obj_get_y(s_remain_lbl) != remain_y) {
        lv_obj_align_to(s_remain_lbl, s_turn_box, LV_ALIGN_OUT_BOTTOM_LEFT, 4, 8);
    }
}

static void set_status(const char *text)
{
    if (text == s_status_text) return;
    s_status_text = text;
    if (!s_status_box) return;
    if (text == NULL) {
        set_hidden(s_status_box, true);
        return;
    }
    lv_label_set_text(s_status_lbl, text);
    set_hidden(s_status_box, false);
}

static void show_committed_frame(void)
{
    s_front ^= 1;
    s_dsc.header.always_zero = 0;
    s_dsc.header.w  = s_scr_w;
    s_dsc.header.h  = s_scr_h;
    s_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
    s_dsc.data      = (const uint8_t *)s_fb[s_front];
    s_dsc.data_size = s_fb_bytes;
    /* Same descriptor pointer every frame — drop LVGL's cached decode of it
     * or the previous picture stays on screen (music_info_view.c hit this). */
    lv_img_cache_invalidate_src(&s_dsc);
    lv_img_set_src(s_img, &s_dsc);
    lv_obj_invalidate(s_img);
    atomic_store(&s_frames, atomic_load(&s_frames) + 1);
    atomic_store(&s_last_frame_us, esp_timer_get_time());
}

/* Names the compositor placed on the last frame. The map rotates; these do
 * not. Doing it with ordinary labels rather than baking text into the frame
 * is what keeps them horizontal and legible at any heading, and it costs one
 * position per label per tick — the text changes only when the ground does. */
static void refresh_labels(void)
{
    /* Labels are now rendered directly onto the map framebuffer with rotated
     * white-halo glyphs in nav_map_render(), so keep the LVGL overlay hidden. */
    if (!s_label_layer) return;
    set_hidden(s_label_layer, true);
}

/* ---- map style (nav_style.c) ------------------------------------------- */

static void style_plate(lv_obj_t *obj, uint32_t bg, uint8_t opa, uint8_t radius,
                        const nav_style_palette_t *st)
{
    if (!obj) return;
    lv_obj_set_style_bg_color(obj, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(obj, (lv_opa_t)opa, 0);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_border_width(obj, st->hud_border_w, 0);
    if (st->hud_border_w) {
        lv_obj_set_style_border_color(obj, lv_color_hex(st->hud_border), 0);
    }
}

static void label_ink(lv_obj_t *lbl, uint32_t colour)
{
    if (!lbl) return;
    lv_obj_set_style_text_color(lbl, lv_color_hex(colour), 0);
}

/* Restyle every LVGL object of the navigator screen to the active palette.
 * Runs on the LVGL task (tick_cb, or init before the timer starts). */
static void apply_style(void)
{
    if (!s_screen) return;
    const nav_style_palette_t *st = nav_style_palette();

    lv_obj_set_style_bg_color(s_screen, lv_color_hex(st->hud_screen_bg), 0);

    style_plate(s_speed_row, st->hud_plate, st->hud_opa_plate, st->hud_radius, st);
    style_plate(s_batt_row, st->hud_plate, st->hud_opa_plate, st->hud_radius, st);
    style_plate(s_turn_box, st->hud_plate, st->hud_opa_btn, st->hud_radius, st);
    style_plate(s_remain_lbl, st->hud_plate, st->hud_opa_btn,
                st->hud_radius_small, st);
    style_plate(s_status_box, st->hud_plate, st->hud_opa_box,
                st->hud_radius_btn, st);
    style_plate(s_phone_batt_box, st->hud_plate, st->hud_opa_box,
                st->hud_radius_btn, st);

    lv_obj_t *plates[] = {
        s_btn_find, s_btn_rot, s_btn_zoom[0], s_btn_zoom[1],
        s_style_btn, s_recentre_btn,
    };
    const lv_color_t accent = lv_color_hex(st->hud_accent);
    const lv_color_t surface = lv_color_hex(st->hud_button);
    for (unsigned i = 0; i < sizeof plates / sizeof plates[0]; i++) {
        lv_obj_t *b = plates[i];
        if (!b) continue;
        const bool round = b == s_btn_zoom[0] || b == s_btn_zoom[1] || b == s_recentre_btn;
        const bool palette = b == s_style_btn;
        style_plate(b, palette ? st->hud_button : st->hud_plate, LV_OPA_90,
                    round ? 31 : 18, st);
        lv_obj_set_style_pad_all(b, 0, 0);
        lv_obj_set_style_border_width(b, palette ? 2 : 1, 0);
        lv_obj_set_style_border_color(b, accent, 0);
        lv_obj_set_style_border_opa(b, palette ? LV_OPA_70 : LV_OPA_30, 0);
        lv_obj_set_style_shadow_width(b, 8, 0);
        lv_obj_set_style_shadow_ofs_y(b, 3, 0);
        lv_obj_set_style_shadow_color(b, lv_color_black(), 0);
        lv_obj_set_style_shadow_opa(b, LV_OPA_30, 0);
        lv_obj_set_style_bg_color(b, lv_color_mix(accent, surface, 72), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_border_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_shadow_width(b, 0, LV_STATE_PRESSED);
    }
    for (unsigned i = 0; i < 3; i++)
        lv_obj_set_style_bg_color(s_zoom_bar[i], lv_color_hex(st->hud_ink), 0);
    style_plate(s_btn_find_x, st->hud_button, st->hud_opa_btn,
                st->hud_radius_btn, st);
    style_plate(s_btn_num, st->hud_button, st->hud_opa_btn,
                st->hud_radius_btn, st);
    style_plate(s_btn_lang, st->hud_button, st->hud_opa_btn,
                st->hud_radius_btn, st);
    if (s_find_box) {
        lv_obj_set_style_bg_color(s_find_box, lv_color_hex(st->hud_field), 0);
        lv_obj_set_style_bg_opa(s_find_box, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_find_box, 0, 0);
        lv_obj_set_style_radius(s_find_box, 0, 0);
    }
    if (s_find_ta) {
        lv_obj_set_style_bg_color(s_find_ta, lv_color_hex(st->hud_button), 0);
        lv_obj_set_style_bg_opa(s_find_ta, (lv_opa_t)st->hud_opa_btn, 0);
        lv_obj_set_style_text_color(s_find_ta, lv_color_hex(st->hud_ink), 0);
        lv_obj_set_style_border_color(s_find_ta, lv_color_hex(st->hud_accent), 0);
    }

    label_ink(s_speed_lbl, st->hud_ink);
    label_ink(s_speed_unit, st->hud_dim);
    label_ink(s_batt_lbl, st->hud_ink);
    label_ink(s_batt_unit, st->hud_dim);
    label_ink(s_turn_dist, st->hud_ink);
    label_ink(s_turn_unit, st->hud_dim);
    label_ink(s_remain_lbl, st->hud_ink);
    label_ink(s_status_lbl, st->hud_ink);
    label_ink(s_phone_batt_lbl, st->hud_ink);
    label_ink(s_find_lbl, st->hud_ink);
    label_ink(s_rot_lbl, st->hud_ink);
    label_ink(s_recentre_lbl, st->hud_ink);
    label_ink(s_style_lbl, st->hud_accent);
    label_ink(s_find_x_lbl, st->hud_ink);
    label_ink(s_num_lbl, st->hud_ink);
    label_ink(s_lang_lbl, st->hud_ink);
    label_ink(s_find_hint, st->hud_dim);

    if (s_cc_img) {
        lv_obj_set_style_img_recolor(s_cc_img, lv_color_hex(st->hud_cc), 0);
    }
    if (s_turn_arrow) {
        lv_obj_set_style_line_color(s_turn_arrow,
                                    lv_color_hex(st->hud_arrow), 0);
    }
    if (s_style_lbl) {
        lv_label_set_text(s_style_lbl, nav_style_short_name(nav_style_get()));
    }

    /* Force the cached colour choices to be recomputed on this tick. */
    s_batt_style_known = -1;
    s_guide_off_route = -1;
    atomic_store(&s_phone_batt_dirty, true);
}

static void style_cb(lv_event_t *e)
{
    (void)e;
    nav_screen_next_style();
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    /* DOUBLE_DIRECT redraws only dirty regions, and an invalidate on a screen
     * that is not live bleeds onto the one that is. Do nothing at all unless
     * the rider is looking at us. */
    if (lv_scr_act() != s_screen) return;

    if (atomic_exchange(&s_style_dirty, false)) apply_style();

    /* Coming back to the map is a question about now, not about where the
     * rider was looking when they last left it. A drag stops the view
     * following them until the GPS button is pressed, which is what you
     * want while the map is up and the wrong thing to keep: the next time
     * the screen came round it was still parked two streets away, with
     * the rider's own marker off at the edge or past it. */
    if (atomic_exchange(&s_recentre_req, false)) {
        if (nav_map_is_panned()) {
            nav_map_pan_reset();
        }
        /* Re-entering NAV must also redraw tiles received while it was
         * hidden, even if the rider is parked and the pose is unchanged.
         * Publishing follow mode queues that redraw on the worker. */
        if (s_look_cb) s_look_cb(true, 0, 0);
        if (s_recentre_btn) set_hidden(s_recentre_btn, true);
    }

    if (atomic_exchange(&s_phone_batt_dirty, false)) {
        refresh_phone_battery();
    }

    if (atomic_load(&s_pending)) {
        /* Block the producer BEFORE exposing pending=false and swapping. */
        atomic_store(&s_retired_busy, true);
        atomic_store(&s_pending, false);
        show_committed_frame();
    }

    /* A caption only when there is nothing to look at, or when the phone
     * said it stopped. Quiet is not a fault: the app skips frames whose
     * pixels did not change, so a parked bike sends nothing for minutes and
     * the last picture is still the right one. */
    refresh_hud();
    refresh_labels();
    /* Stack phone charge over bike charge, with the GPS button above both.
     * Resolve actual font height once after each visibility change, not per tick. */
    if (!s_battery_stack_placed && s_recentre_btn && s_batt_row && s_phone_batt_box) {
        s_battery_stack_placed = true;
        lv_obj_update_layout(s_batt_row);
        const bool phone_visible = !lv_obj_has_flag(s_phone_batt_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_align_to(s_phone_batt_box, s_batt_row, LV_ALIGN_OUT_TOP_RIGHT, 0, -6);
        lv_obj_align_to(s_recentre_btn, s_batt_row, LV_ALIGN_OUT_TOP_RIGHT,
                        -2, phone_visible ? -46 : -10);
    }
    refresh_guide();
    refresh_heading();
    refresh_results();

    const bool have_frame = atomic_load(&s_frames) > 0;
    if (!atomic_load(&s_phone)) {
        set_status("No phone");
    } else if (!atomic_load(&s_streaming)) {
        set_status("Waiting for app");
    } else if (esp_timer_get_time() < atomic_load(&s_activity_until_us)) {
        set_status(atomic_load(&s_activity));
    } else if (!have_frame) {
        set_status("Loading map...");
    } else if (esp_timer_get_time() - atomic_load(&s_last_position_us) > 1500000) {
        set_status("Waiting for GPS");
    } else if (atomic_load(&s_map_missing)) {
        set_status("Loading map...");
    } else {
        set_status(NULL);
    }
}

esp_err_t nav_screen_init(void)
{
    if (s_screen) return ESP_OK;

    /* Before the buffers, because it decides how big they are. LVGL is up by
     * now — display_init runs first — and this needs no lock: it reads the
     * resolution the driver was created with, which nothing changes. */
    const lv_coord_t hor = lv_disp_get_hor_res(NULL);
    const lv_coord_t ver = lv_disp_get_ver_res(NULL);
    if (hor > 0 && ver > 0) {
        s_scr_w = (int)hor;
        s_scr_h = (int)ver;
    }

    size_t line = 64;
    if (esp_cache_get_alignment(MALLOC_CAP_SPIRAM, &line) != ESP_OK || line == 0) {
        line = 64;
    }
    s_fb_bytes = ((size_t)s_scr_w * s_scr_h * 2 + line - 1) & ~(line - 1);
    for (int i = 0; i < 2; i++) {
        /* The JPEG decoder and the PPA both write here over DMA. */
        s_fb[i] = heap_caps_aligned_calloc(line, 1, s_fb_bytes,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
        if (!s_fb[i]) {
            ESP_LOGE(TAG, "no PSRAM for a %u-byte framebuffer", (unsigned)s_fb_bytes);
            for (int j = 0; j < 2; j++) {
                if (s_fb[j]) { heap_caps_free(s_fb[j]); s_fb[j] = NULL; }
            }
            return ESP_ERR_NO_MEM;
        }
    }

    if (bsp_display_lock(1000) != ESP_OK) {
        ESP_LOGE(TAG, "lvgl lock timeout");
        return ESP_FAIL;
    }

    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(0x040A18), 0);
    lv_obj_set_style_text_font(s_screen, &lv_font_Orbitron_SemiBold_14, 0);
    lv_obj_clear_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);

    s_img = lv_img_create(s_screen);
    lv_obj_set_pos(s_img, 0, 0);
    lv_obj_set_size(s_img, s_scr_w, s_scr_h);
    /* Drag to move the map. CLICKABLE is what makes an image take touch at
     * all; there is no click handler on it any more, only the drag. */
    lv_obj_add_flag(s_img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_img, map_drag_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_img, map_released_cb, LV_EVENT_RELEASED, NULL);

    /* The names sit above the bitmap and below the HUD. The layer itself is
     * transparent and not clickable, so a drag lands on the map underneath. */
    s_label_layer = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_label_layer);
    lv_obj_set_pos(s_label_layer, 0, 0);
    lv_obj_set_size(s_label_layer, s_scr_w, s_scr_h);
    lv_obj_clear_flag(s_label_layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_label_layer, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < NAV_MAP_LABELS_MAX; i++) {
        lv_obj_t *o = lv_label_create(s_label_layer);
        lv_obj_set_style_text_font(o, &aabridge_font_24, 0);
        lv_obj_set_style_text_color(o, lv_color_hex(0x33373D), 0);
        lv_obj_set_style_bg_color(o, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_60, 0);
        lv_obj_set_style_border_width(o, 0, 0);
        lv_obj_set_style_radius(o, 5, 0);
        lv_obj_set_style_pad_hor(o, 4, 0);
        lv_obj_set_style_pad_ver(o, 0, 0);
        lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE);
        lv_label_set_text(o, "");
        set_hidden(o, true);
        s_label_obj[i] = o;
        s_label_w[i] = s_label_h[i] = 0;
        s_label_px[i] = s_label_py[i] = INT16_MIN;
        s_label_angle[i] = 0;
    }

    /* One short line between the speed and battery plates. */
    s_status_box = lv_obj_create(s_screen);
    const int status_width = s_scr_w < 600 ? 244 : 280;
    lv_obj_set_size(s_status_box, status_width, 38);
    lv_obj_align(s_status_box, LV_ALIGN_BOTTOM_MID, 0, s_scr_w < 600 ? -110 : -10);
    lv_obj_set_style_bg_color(s_status_box, lv_color_hex(0x1c2530), 0);
    lv_obj_set_style_bg_opa(s_status_box, LV_OPA_80, 0);
    lv_obj_set_style_border_width(s_status_box, 0, 0);
    lv_obj_set_style_radius(s_status_box, 12, 0);
    lv_obj_clear_flag(s_status_box, LV_OBJ_FLAG_SCROLLABLE);

    s_status_lbl = lv_label_create(s_status_box);
    /* A fixed single line keeps activity messages clear of the map controls. */
    lv_obj_set_width(s_status_lbl, status_width - 16);
    lv_label_set_long_mode(s_status_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_status_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_status_lbl);
    lv_obj_set_style_text_color(s_status_lbl, lv_color_white(), 0);
    lv_obj_set_style_text_font(s_status_lbl, &lv_font_Orbitron_SemiBold_16, 0);
    lv_label_set_text(s_status_lbl, "No phone");
    s_status_text = "No phone";

    /* Second, smaller battery readout. Leave the top left to the turn cue. */
    s_phone_batt_box = lv_obj_create(s_screen);
    lv_obj_set_size(s_phone_batt_box, LV_SIZE_CONTENT, 30);
    lv_obj_set_style_bg_color(s_phone_batt_box, lv_color_hex(0x1c2530), 0);
    lv_obj_set_style_bg_opa(s_phone_batt_box, LV_OPA_80, 0);
    lv_obj_set_style_border_width(s_phone_batt_box, 0, 0);
    lv_obj_set_style_radius(s_phone_batt_box, 12, 0);
    lv_obj_set_style_pad_hor(s_phone_batt_box, 10, 0);
    lv_obj_set_style_pad_ver(s_phone_batt_box, 0, 0);
    lv_obj_clear_flag(s_phone_batt_box, LV_OBJ_FLAG_SCROLLABLE);
    s_phone_batt_lbl = lv_label_create(s_phone_batt_box);
    lv_obj_set_style_text_color(s_phone_batt_lbl, lv_color_white(), 0);
    lv_obj_set_style_text_font(s_phone_batt_lbl, &lv_font_Orbitron_SemiBold_14, 0);
    lv_label_set_text(s_phone_batt_lbl, "");
    lv_obj_center(s_phone_batt_lbl);
    set_hidden(s_phone_batt_box, true);
    atomic_store(&s_phone_batt_dirty, true);

    lv_obj_t *left = hud_row_create(s_screen, LV_ALIGN_BOTTOM_LEFT, 10, -8);
    s_speed_row = left;
    /* Cruise sits to the left of the digits, as it does in Android Auto, so
     * engaging it never shifts the speed. */
    s_cc_img = lv_img_create(left);
    lv_img_set_src(s_cc_img, &_cruise_control_alpha_38x38);
    lv_obj_set_style_img_recolor(s_cc_img, lv_color_hex(CC_COLOUR), 0);
    lv_obj_set_style_img_recolor_opa(s_cc_img, LV_OPA_COVER, 0);
    set_hidden(s_cc_img, true);
    s_speed_lbl = hud_text(left, &lv_font_Antonio_Regular_64, 0xFFFFFF);
    s_speed_unit = hud_text(left, &lv_font_Antonio_Regular_22, 0xC8D0D8);

    s_batt_row = hud_row_create(s_screen, LV_ALIGN_BOTTOM_RIGHT, -10, -8);
    s_batt_lbl = hud_text(s_batt_row, &lv_font_Antonio_Regular_64, 0xFFFFFF);
    s_batt_unit = hud_text(s_batt_row, &lv_font_Antonio_Regular_22, 0xC8D0D8);
    lv_label_set_text(s_batt_unit, "%");

    /* One column owns the control spacing on both panel sizes. Independent
     * top/right and middle/right anchors put FIND on top of ROT at 480 px. */
    lv_obj_t *controls = lv_obj_create(s_screen);
    lv_obj_remove_style_all(controls);
    lv_obj_set_size(controls, 96, LV_SIZE_CONTENT);
    lv_obj_align(controls, LV_ALIGN_TOP_RIGHT, -12, 10);
    lv_obj_set_flex_flow(controls, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(controls, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(controls, 12, 0);
    lv_obj_clear_flag(controls, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    /* "FIND" opens the keyboard. */
    lv_obj_t *find = lv_btn_create(controls);
    s_btn_find = find;
    lv_obj_set_size(find, 96, 56);
    lv_obj_set_style_bg_color(find, lv_color_hex(HUD_PLATE), 0);
    lv_obj_set_style_bg_opa(find, LV_OPA_70, 0);
    lv_obj_set_style_radius(find, 12, 0);
    lv_obj_add_event_cb(find, find_open_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *find_lbl = lv_label_create(find);
    s_find_lbl = find_lbl;
    lv_label_set_text(find_lbl, "FIND");
    lv_obj_set_style_text_font(find_lbl, &lv_font_Orbitron_SemiBold_16, 0);
    lv_obj_center(find_lbl);

    /* The overlay: a line to type in, what came back, and a keyboard. */
    s_find_box = lv_obj_create(s_screen);
    lv_obj_set_size(s_find_box, s_scr_w, s_scr_h);
    lv_obj_align(s_find_box, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_bg_color(s_find_box, lv_color_hex(0x0c1116), 0);
    lv_obj_set_style_bg_opa(s_find_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_find_box, 0, 0);
    lv_obj_set_style_radius(s_find_box, 0, 0);
    lv_obj_set_style_pad_all(s_find_box, 0, 0);
    lv_obj_clear_flag(s_find_box, LV_OBJ_FLAG_SCROLLABLE);
    set_hidden(s_find_box, true);

    s_find_ta = lv_textarea_create(s_find_box);
    lv_obj_set_size(s_find_ta, UI_SX(460), 56);
    lv_obj_align(s_find_ta, LV_ALIGN_TOP_LEFT, 12, 10);
    lv_textarea_set_one_line(s_find_ta, true);
    lv_textarea_set_placeholder_text(s_find_ta, "street, cafe, address");
    lv_obj_set_style_text_font(s_find_ta, &aabridge_font_24, 0);
    lv_obj_add_event_cb(s_find_ta, query_changed_cb, LV_EVENT_VALUE_CHANGED,
                        NULL);

    lv_obj_t *find_x = lv_btn_create(s_find_box);
    s_btn_find_x = find_x;
    lv_obj_set_size(find_x, 90, 56);
    lv_obj_align(find_x, LV_ALIGN_TOP_RIGHT, -12, 10);
    lv_obj_set_style_bg_color(find_x, lv_color_hex(0x3A4450), 0);
    lv_obj_add_event_cb(find_x, find_close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *find_x_lbl = lv_label_create(find_x);
    s_find_x_lbl = find_x_lbl;
    lv_label_set_text(find_x_lbl, "BACK");
    lv_obj_set_style_text_font(find_x_lbl, &aabridge_font_24, 0);
    lv_obj_center(find_x_lbl);

    s_find_list = lv_obj_create(s_find_box);
    lv_obj_set_size(s_find_list, s_scr_w - 24, 150);
    lv_obj_align(s_find_list, LV_ALIGN_TOP_LEFT, 12, 74);
    lv_obj_set_style_bg_opa(s_find_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_find_list, 0, 0);
    lv_obj_set_style_pad_all(s_find_list, 0, 0);
    lv_obj_set_style_pad_row(s_find_list, 6, 0);
    lv_obj_set_flex_flow(s_find_list, LV_FLEX_FLOW_COLUMN);

    s_find_hint = lv_label_create(s_find_box);
    lv_obj_align(s_find_hint, LV_ALIGN_TOP_LEFT, 14, 80);
    lv_obj_set_style_text_color(s_find_hint, lv_color_hex(0x9AA7B4), 0);
    lv_obj_set_style_text_font(s_find_hint, &aabridge_font_24, 0);
    lv_label_set_text(s_find_hint, "");

    /* LVGL's own "1#" layer has the digits but no decimal point, and the
     * letters layer has the point but no digits — so a pair of coordinates
     * could not be typed at all. This switches to the number PAD, which has
     * both. */
    lv_obj_t *num = lv_btn_create(s_find_box);
    s_btn_num = num;
    lv_obj_set_size(num, 90, 56);
    lv_obj_align(num, LV_ALIGN_TOP_RIGHT, -110, 10);
    lv_obj_set_style_bg_color(num, lv_color_hex(0x3A4450), 0);
    lv_obj_add_event_cb(num, num_mode_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *num_lbl = lv_label_create(num);
    s_num_lbl = num_lbl;
    lv_label_set_text(num_lbl, "123");
    lv_obj_set_style_text_font(num_lbl, &aabridge_font_24, 0);
    lv_obj_center(num_lbl);

    /* Cyrillic. Same place a phone puts it: next to the number key. */
    lv_obj_t *lang = lv_btn_create(s_find_box);
    s_btn_lang = lang;
    lv_obj_set_size(lang, 90, 56);
    lv_obj_align(lang, LV_ALIGN_TOP_RIGHT, -208, 10);
    lv_obj_set_style_bg_color(lang, lv_color_hex(0x3A4450), 0);
    lv_obj_add_event_cb(lang, lang_mode_cb, LV_EVENT_CLICKED, NULL);
    s_lang_lbl = lv_label_create(lang);
    lv_label_set_text(s_lang_lbl, "АБВ");
    lv_obj_set_style_text_font(s_lang_lbl, &aabridge_font_24, 0);
    lv_obj_center(s_lang_lbl);

    s_find_kb = lv_keyboard_create(s_find_box);
    lv_obj_set_size(s_find_kb, s_scr_w, 240);
    lv_obj_align(s_find_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    /* Montserrat 24, not our subsetted font: the keyboard's backspace,
     * enter and hide keys are LV_SYMBOL glyphs from the FontAwesome range,
     * and a font without them draws four empty boxes along the bottom row
     * (the same trap as the zoom buttons, found the same way). */
    s_kb_font = aabridge_font_24;
    s_kb_font.fallback = &lv_font_montserrat_24;
    lv_obj_set_style_text_font(s_find_kb, &s_kb_font, 0);
    lv_keyboard_set_map(s_find_kb, LV_KEYBOARD_MODE_USER_1, kb_map_ru,
                        kb_ctrl_ru);
    lv_keyboard_set_textarea(s_find_kb, s_find_ta);
    lv_obj_add_event_cb(s_find_kb, query_ready_cb, LV_EVENT_READY, NULL);

    /* Zoom buttons down the right edge, above the charge readout. The level
     * itself is deliberately not shown: the map is the whole point, and a
     * "z17" badge over the ground is clutter. */
    /* The camera mode is the button caption, so AUTO/NORTH never needs an
     * extra badge beside FIND. Keep it wide enough for NORTH. */
    {
        lv_obj_t *b = lv_btn_create(controls);
        s_btn_rot = b;
        lv_obj_set_size(b, 96, 56);
        lv_obj_set_style_bg_color(b, lv_color_hex(HUD_PLATE), 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_70, 0);
        lv_obj_set_style_radius(b, 14, 0);
        lv_obj_set_style_pad_all(b, 0, 0);
        lv_obj_add_event_cb(b, rotate_cb, LV_EVENT_CLICKED, NULL);
        s_rot_lbl = lv_label_create(b);
        lv_obj_set_width(s_rot_lbl, lv_pct(100));
        lv_label_set_long_mode(s_rot_lbl, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(s_rot_lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(s_rot_lbl, &lv_font_Orbitron_SemiBold_16, 0);
        lv_label_set_text(s_rot_lbl, "AUTO");
        lv_obj_center(s_rot_lbl);
    }
    const lv_event_cb_t zbtns[] = { zoom_in_cb, zoom_out_cb };
    for (unsigned i = 0; i < sizeof zbtns / sizeof zbtns[0]; i++) {
        lv_obj_t *b = lv_btn_create(controls);
        s_btn_zoom[i] = b;
        lv_obj_set_size(b, 62, 62);
        lv_obj_set_style_bg_color(b, lv_color_hex(HUD_PLATE), 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_70, 0);
        lv_obj_set_style_radius(b, 14, 0);
        lv_obj_add_event_cb(b, zbtns[i], LV_EVENT_CLICKED, NULL);
        /* Equal stroke lengths and optical centres, independent of the font. */
        for (int vertical = 0; vertical <= (i == 0); vertical++) {
            lv_obj_t *bar = lv_obj_create(b);
            s_zoom_bar[vertical ? 2 : i] = bar;
            lv_obj_remove_style_all(bar);
            lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_size(bar, vertical ? 4 : 26, vertical ? 26 : 4);
            lv_obj_set_style_radius(bar, 2, 0);
            lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
            lv_obj_center(bar);
        }
    }
    /* The map look: cycles Organic Maps Light, PopkaMaps Neon Blue and
     * Roadster. Kept in NVS by nav_style.c; the restyle lands on the next
     * tick and the worker redraws the map in the new palette. */
    /* Keep the palette immediately to the left of FIND on both panels. */
    s_style_btn = lv_btn_create(s_screen);
    lv_obj_set_size(s_style_btn, 96, 56);
    lv_obj_update_layout(controls);
    lv_obj_align_to(s_style_btn, s_btn_find, LV_ALIGN_OUT_LEFT_MID, -12, 0);
    lv_obj_set_style_pad_all(s_style_btn, 0, 0);
    lv_obj_add_event_cb(s_style_btn, style_cb, LV_EVENT_CLICKED, NULL);
    s_style_lbl = lv_label_create(s_style_btn);
    lv_obj_set_width(s_style_lbl, lv_pct(100));
    lv_label_set_long_mode(s_style_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(s_style_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(s_style_lbl, nav_style_short_name(nav_style_get()));
    lv_obj_set_style_text_font(s_style_lbl, &lv_font_Orbitron_SemiBold_16, 0);
    lv_obj_center(s_style_lbl);
    /* Back to the rider. Only there when the map has been dragged away from
     * them — on a screen this size an always-present button would be one more
     * thing between the rider and the map. */
    s_recentre_btn = lv_btn_create(s_screen);
    lv_obj_set_size(s_recentre_btn, 62, 62);
    lv_obj_align(s_recentre_btn, LV_ALIGN_RIGHT_MID, -12, 132);
    lv_obj_set_style_bg_color(s_recentre_btn, lv_color_hex(HUD_PLATE), 0);
    lv_obj_set_style_bg_opa(s_recentre_btn, LV_OPA_70, 0);
    lv_obj_set_style_radius(s_recentre_btn, 14, 0);
    lv_obj_add_event_cb(s_recentre_btn, recentre_cb, LV_EVENT_CLICKED, NULL);
    set_hidden(s_recentre_btn, true);
    {
        /* Plain ASCII, like FIND: the panel's font carries
         * Latin, Cyrillic and punctuation, and nothing from LVGL's symbol
         * range — LV_SYMBOL_GPS came out as an empty box. */
        lv_obj_t *l = lv_label_create(s_recentre_btn);
        s_recentre_lbl = l;
        lv_label_set_text(l, "GPS");
        lv_obj_set_style_text_font(l, &lv_font_Orbitron_SemiBold_16, 0);
        lv_obj_center(l);
    }

    /* The turn plate: where to go next, and how far. Top left, clear of the
     * destination prompt in the middle. */
    s_turn_box = hud_row_create(s_screen, LV_ALIGN_TOP_LEFT, 10, 10);
    lv_obj_set_style_pad_column(s_turn_box, 10, 0);
    set_hidden(s_turn_box, true);

    s_turn_arrow = lv_line_create(s_turn_box);
    lv_obj_set_size(s_turn_arrow, 60, 66);
    lv_obj_set_style_line_color(s_turn_arrow, lv_color_white(), 0);
    lv_obj_set_style_line_width(s_turn_arrow, 8, 0);
    lv_obj_set_style_line_rounded(s_turn_arrow, true, 0);
    lv_line_set_points(s_turn_arrow, k_arrows[NAV_TURN_STRAIGHT].p,
                       k_arrows[NAV_TURN_STRAIGHT].n);

    s_turn_dist = hud_text(s_turn_box, &lv_font_Antonio_Regular_64, 0xFFFFFF);
    s_turn_unit = hud_text(s_turn_box, &lv_font_Antonio_Regular_22, 0xC8D0D8);

    /* What is left of the ride, under the turn plate. */
    s_remain_lbl = lv_label_create(s_screen);
    lv_obj_align(s_remain_lbl, LV_ALIGN_TOP_LEFT, 14, 92);
    lv_obj_set_style_text_color(s_remain_lbl, lv_color_white(), 0);
    lv_obj_set_style_text_font(s_remain_lbl, &lv_font_Orbitron_SemiBold_14, 0);
    lv_obj_set_style_bg_color(s_remain_lbl, lv_color_hex(HUD_PLATE), 0);
    lv_obj_set_style_bg_opa(s_remain_lbl, LV_OPA_70, 0);
    lv_obj_set_style_pad_hor(s_remain_lbl, 8, 0);
    lv_obj_set_style_pad_ver(s_remain_lbl, 3, 0);
    lv_obj_set_style_radius(s_remain_lbl, 8, 0);
    lv_label_set_text(s_remain_lbl, "");
    set_hidden(s_remain_lbl, true);

    /* Apply the saved style to every object created above before the timer
     * starts touching it. */
    apply_style();
    atomic_store(&s_style_dirty, false);

    s_tick = lv_timer_create(tick_cb, TICK_PERIOD_MS, NULL);

    bsp_display_unlock();
    ESP_LOGI(TAG, "navigator screen ready (%dx%d, 2 x %u-byte framebuffers)",
             s_scr_w, s_scr_h, (unsigned)s_fb_bytes);
    return ESP_OK;
}

lv_obj_t *nav_screen_get(void) { return s_screen; }

int nav_screen_width(void)  { return s_scr_w; }
int nav_screen_height(void) { return s_scr_h; }

uint16_t *nav_screen_back_buffer(void)
{
    if (!s_fb[0] || !s_fb[1]) return NULL;
    if (atomic_load(&s_pending)) return NULL;
    if (atomic_load(&s_retired_busy)) return NULL;
    return s_fb[s_front ^ 1];
}

size_t nav_screen_back_buffer_bytes(void) { return s_fb_bytes; }

void nav_screen_commit(void) { atomic_store(&s_pending, true); }

void nav_screen_refresh_complete(void)
{
    atomic_store(&s_retired_busy, false);
}

void nav_screen_set_active(bool active)
{
    atomic_store(&s_active, active);
    /* Done on the LVGL tick rather than here: ui_mode_set calls this from
     * whichever task made the gesture, and both the pan state and the
     * button belong to LVGL. */
    if (active) atomic_store(&s_recentre_req, true);
}
bool nav_screen_active(void) { return atomic_load(&s_active); }

void nav_screen_set_dest_cb(nav_screen_dest_cb_t cb) { s_dest_cb = cb; }
void nav_screen_set_zoom_cb(nav_screen_zoom_cb_t cb) { s_zoom_cb = cb; }
void nav_screen_set_pan_cb(nav_screen_pan_cb_t cb) { s_pan_cb = cb; }
void nav_screen_set_heading_cb(nav_screen_heading_cb_t cb) { s_heading_cb = cb; }
void nav_screen_set_style_cb(nav_screen_style_cb_t cb) { s_style_cb = cb; }
void nav_screen_set_look_cb(nav_screen_look_cb_t cb) { s_look_cb = cb; }
void nav_screen_set_search_cb(nav_screen_search_cb_t cb) { s_search_cb = cb; }

nav_style_t nav_screen_style(void)
{
    return nav_style_get();
}

bool nav_screen_set_style(nav_style_t style)
{
    if (!nav_style_set(style)) return false;
    /* The LVGL task applies the HUD palette on its next tick; the worker
     * rerasterizes visible vectors and recomposes the map in the new style. */
    atomic_store(&s_style_dirty, true);
    if (s_style_cb) s_style_cb();
    return true;
}

nav_style_t nav_screen_next_style(void)
{
    const nav_style_t cur = nav_style_get();
    const nav_style_t next = (nav_style_t)(((int)cur + 1) % NAV_STYLE_COUNT);
    nav_screen_set_style(next);
    return next;
}

void nav_screen_set_results(const nav_search_hit_t *hits, size_t n)
{
    if (n > NAV_SEARCH_MAX) n = NAV_SEARCH_MAX;
    if (hits && n) memcpy(s_hits, hits, n * sizeof(s_hits[0]));
    atomic_store(&s_nhits, (int)n);
    atomic_store(&s_hits_fresh, true);
}

void nav_screen_set_phone(bool connected)
{
    atomic_store(&s_phone, connected);
    if (!connected) atomic_store(&s_streaming, false);
}

/* The phone's own charge. Called from the BLE task, so it stores atomics and
 * lets the LVGL tick draw; percent < 0 means the phone has not said yet. */
void nav_screen_set_phone_battery(int percent, bool charging)
{
    if (percent < 0) percent = -1;
    if (percent > 100) percent = 100;
    atomic_store(&s_phone_batt_pct, percent);
    atomic_store(&s_phone_batt_chg, charging);
    atomic_store(&s_phone_batt_dirty, true);
}

void nav_screen_set_streaming(bool streaming)
{
    atomic_store(&s_streaming, streaming);
}

uint32_t nav_screen_frames_shown(void) { return atomic_load(&s_frames); }
int64_t  nav_screen_last_frame_us(void) { return atomic_load(&s_last_frame_us); }
