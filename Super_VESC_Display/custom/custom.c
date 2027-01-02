/*
* Copyright 2024 NXP
* NXP Proprietary. This software is owned or controlled by NXP and may only be used strictly in
* accordance with the applicable license terms. By expressly accepting such terms or by downloading, installing,
* activating and/or otherwise using the software, you are agreeing that you have read, and that you agree to
* comply with and are bound by, such license terms.  If you do not agree to be bound by the applicable license
* terms, then you may not retain, install, activate or otherwise use the software.
*/


/*********************
 *      INCLUDES
 *********************/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdatomic.h>
#include "lvgl.h"
#include "ui_geom.h"
#include "custom.h"
#include "settings_wrapper.h"
#include "debug_overlay.h"
#include "pal_capabilities.h"
#include "dashboard_theme.h"
#include "theme_ref.h"
#include "theme_generic.h"
#include "sps_hud_icons.h"
#ifdef RPI3A_PORT
#include "rpi_wifi_sta.h"
#include "rpi_vesc.h"
static lv_obj_t   *s_rpi_wifi_sw = NULL;
static lv_obj_t   *s_rpi_wifi_ssid = NULL;
static lv_obj_t   *s_rpi_wifi_pass = NULL;
static lv_obj_t   *s_rpi_wifi_ip_lbl = NULL;
static lv_obj_t   *s_rpi_can_lbl = NULL;
static lv_obj_t   *s_rpi_wifi_kb = NULL;
static lv_obj_t   *s_rpi_wifi_scan_modal = NULL;
static lv_obj_t   *s_rpi_wifi_scan_list = NULL;
static lv_timer_t *s_rpi_wifi_tmr = NULL;
static bool        s_rpi_wifi_scan_wait = false;

static void rpi_wifi_kb_close(void)
{
    if (s_rpi_wifi_kb) {
        lv_obj_del(s_rpi_wifi_kb);
        s_rpi_wifi_kb = NULL;
    }
    if (s_rpi_wifi_pass && lv_obj_is_valid(s_rpi_wifi_pass)) {
        lv_textarea_set_password_mode(s_rpi_wifi_pass, true);
    }
}

static void rpi_wifi_scan_close(void)
{
    s_rpi_wifi_scan_wait = false;
    if (s_rpi_wifi_scan_modal && lv_obj_is_valid(s_rpi_wifi_scan_modal)) {
        lv_obj_del(s_rpi_wifi_scan_modal);
    }
    s_rpi_wifi_scan_modal = NULL;
    s_rpi_wifi_scan_list = NULL;
}

static void rpi_wifi_kb_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY || code == LV_EVENT_CANCEL) {
        rpi_wifi_kb_close();
    }
}

static void rpi_wifi_ta_focus_cb(lv_event_t *e)
{
    lv_obj_t *ta = lv_event_get_target(e);
    rpi_wifi_scan_close();
    /* Show password text while typing so typos are visible */
    if (s_rpi_wifi_pass && lv_obj_is_valid(s_rpi_wifi_pass)) {
        lv_textarea_set_password_mode(s_rpi_wifi_pass, ta != s_rpi_wifi_pass);
    }
    if (!s_rpi_wifi_kb) {
        s_rpi_wifi_kb = lv_keyboard_create(lv_layer_top());
        lv_obj_set_size(s_rpi_wifi_kb, 800, 210);
        lv_obj_align(s_rpi_wifi_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_add_event_cb(s_rpi_wifi_kb, rpi_wifi_kb_event_cb, LV_EVENT_ALL, NULL);
    }
    lv_keyboard_set_textarea(s_rpi_wifi_kb, ta);
    /* Scroll the System tab so the active textarea sits cleanly above the bottom keyboard */
    lv_obj_t *pg = lv_obj_get_parent(ta);
    if (pg) {
        lv_obj_set_style_pad_bottom(pg, 240, 0);
        lv_obj_update_layout(pg);
        lv_coord_t target_y = lv_obj_get_y(ta) - 110;
        if (target_y < 0) target_y = 0;
        lv_obj_scroll_to_y(pg, target_y, LV_ANIM_ON);
    }
}

static void rpi_wifi_scan_pick_cb(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_target(e);
    const char *ssid = (const char *)lv_event_get_user_data(e);
    if (ssid && s_rpi_wifi_ssid && lv_obj_is_valid(s_rpi_wifi_ssid)) {
        lv_textarea_set_text(s_rpi_wifi_ssid, ssid);
    }
    (void)btn;
    rpi_wifi_scan_close();
    /* Open keyboard on password field for quick entry */
    if (s_rpi_wifi_pass && lv_obj_is_valid(s_rpi_wifi_pass)) {
        lv_event_send(s_rpi_wifi_pass, LV_EVENT_CLICKED, NULL);
    }
}

static void rpi_wifi_scan_close_cb(lv_event_t *e)
{
    (void)e;
    rpi_wifi_scan_close();
}

static char s_rpi_scan_ssids[16][65];

static void rpi_wifi_scan_populate(void)
{
    if (!s_rpi_wifi_scan_list || !lv_obj_is_valid(s_rpi_wifi_scan_list)) return;
    lv_obj_clean(s_rpi_wifi_scan_list);

    rpi_wifi_ap_t aps[16];
    int n = rpi_wifi_sta_get_scan_results(aps, 16);
    if (n <= 0) {
        lv_obj_t *empty = lv_label_create(s_rpi_wifi_scan_list);
        lv_label_set_text(empty, "No 2.4 GHz networks found");
        lv_obj_set_style_text_color(empty, lv_color_hex(0xFF9A4A), 0);
        lv_obj_set_style_text_font(empty, &lv_font_Orbitron_SemiBold_14, 0);
        return;
    }

    for (int i = 0; i < n; i++) {
        snprintf(s_rpi_scan_ssids[i], sizeof(s_rpi_scan_ssids[i]), "%s", aps[i].ssid);
        lv_obj_t *btn = lv_btn_create(s_rpi_wifi_scan_list);
        lv_obj_set_size(btn, LV_PCT(100), 42);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x161D28), 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x243246), LV_STATE_PRESSED);
        lv_obj_set_style_border_color(btn, lv_color_hex(0x2E3B4E), 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_radius(btn, 6, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_add_event_cb(btn, rpi_wifi_scan_pick_cb, LV_EVENT_CLICKED, s_rpi_scan_ssids[i]);

        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text_fmt(lbl, "%s   (%d dBm)%s",
                              aps[i].ssid, aps[i].rssi, aps[i].secured ? " [WPA]" : "");
        lv_obj_set_style_text_color(lbl, lv_color_hex(0xF4F7FA), 0);
        lv_obj_set_style_text_font(lbl, &lv_font_Orbitron_SemiBold_14, 0);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 8, 0);
    }
}

static void rpi_wifi_scan_btn_cb(lv_event_t *e)
{
    (void)e;
    rpi_wifi_kb_close();
    rpi_wifi_scan_close();

    s_rpi_wifi_scan_modal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_rpi_wifi_scan_modal, 560, 340);
    lv_obj_center(s_rpi_wifi_scan_modal);
    lv_obj_set_style_bg_color(s_rpi_wifi_scan_modal, lv_color_hex(0x0D1117), 0);
    lv_obj_set_style_bg_opa(s_rpi_wifi_scan_modal, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_rpi_wifi_scan_modal, lv_color_hex(0x00B8FF), 0);
    lv_obj_set_style_border_width(s_rpi_wifi_scan_modal, 2, 0);
    lv_obj_set_style_radius(s_rpi_wifi_scan_modal, 10, 0);
    lv_obj_set_style_pad_all(s_rpi_wifi_scan_modal, 12, 0);
    lv_obj_clear_flag(s_rpi_wifi_scan_modal, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *hdr = lv_label_create(s_rpi_wifi_scan_modal);
    lv_label_set_text(hdr, "Wi-Fi Networks (2.4 GHz)");
    lv_obj_set_style_text_color(hdr, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(hdr, &lv_font_Orbitron_SemiBold_16, 0);
    lv_obj_align(hdr, LV_ALIGN_TOP_LEFT, 4, 4);

    lv_obj_t *cls = lv_btn_create(s_rpi_wifi_scan_modal);
    lv_obj_set_size(cls, 80, 32);
    lv_obj_align(cls, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_set_style_bg_color(cls, lv_color_hex(0x2A1418), 0);
    lv_obj_set_style_border_color(cls, lv_color_hex(0xFF4D4F), 0);
    lv_obj_set_style_border_width(cls, 1, 0);
    lv_obj_add_event_cb(cls, rpi_wifi_scan_close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *clbl = lv_label_create(cls);
    lv_label_set_text(clbl, "Close");
    lv_obj_set_style_text_font(clbl, &lv_font_Orbitron_SemiBold_14, 0);
    lv_obj_center(clbl);

    s_rpi_wifi_scan_list = lv_obj_create(s_rpi_wifi_scan_modal);
    lv_obj_set_size(s_rpi_wifi_scan_list, 532, 268);
    lv_obj_align(s_rpi_wifi_scan_list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(s_rpi_wifi_scan_list, lv_color_hex(0x090C10), 0);
    lv_obj_set_style_border_width(s_rpi_wifi_scan_list, 0, 0);
    lv_obj_set_style_pad_all(s_rpi_wifi_scan_list, 6, 0);
    lv_obj_set_style_pad_row(s_rpi_wifi_scan_list, 6, 0);
    lv_obj_set_flex_flow(s_rpi_wifi_scan_list, LV_FLEX_FLOW_COLUMN);

    lv_obj_t *wait_lbl = lv_label_create(s_rpi_wifi_scan_list);
    lv_label_set_text(wait_lbl, "Scanning Wi-Fi...");
    lv_obj_set_style_text_color(wait_lbl, lv_color_hex(0x62C2FF), 0);
    lv_obj_set_style_text_font(wait_lbl, &lv_font_Orbitron_SemiBold_14, 0);

    s_rpi_wifi_scan_wait = true;
    rpi_wifi_sta_start_scan();
}

static void rpi_wifi_ip_refresh_cb(lv_timer_t *t)
{
    (void)t;
    if (s_rpi_wifi_scan_wait && !rpi_wifi_sta_is_scanning()) {
        s_rpi_wifi_scan_wait = false;
        rpi_wifi_scan_populate();
    }
    if (s_rpi_wifi_ip_lbl && lv_obj_is_valid(s_rpi_wifi_ip_lbl)) {
        char st[128];
        rpi_wifi_sta_get_status(st, sizeof(st));
        lv_label_set_text(s_rpi_wifi_ip_lbl, st);
    }
    if (s_rpi_can_lbl && lv_obj_is_valid(s_rpi_can_lbl)) {
        char cst[128];
        bool can_ok = false;
        rpi_vesc_get_can_status(cst, sizeof(cst), &can_ok);
        lv_label_set_text(s_rpi_can_lbl, cst);
        lv_obj_set_style_text_color(s_rpi_can_lbl,
            lv_color_hex(can_ok ? 0x00E676 : 0xFF9A4A), 0);
    }
}

static void rpi_wifi_apply_cb(lv_event_t *e)
{
    (void)e;
    rpi_wifi_kb_close();
    bool en = s_rpi_wifi_sw ? lv_obj_has_state(s_rpi_wifi_sw, LV_STATE_CHECKED) : false;
    const char *ssid = s_rpi_wifi_ssid ? lv_textarea_get_text(s_rpi_wifi_ssid) : "";
    const char *pass = s_rpi_wifi_pass ? lv_textarea_get_text(s_rpi_wifi_pass) : "";
    rpi_wifi_sta_apply(en, ssid, pass);
    rpi_wifi_ip_refresh_cb(NULL);
}

static void rpi_wifi_connect_btn_cb(lv_event_t *e)
{
    (void)e;
    rpi_wifi_kb_close();
    const char *ssid = s_rpi_wifi_ssid ? lv_textarea_get_text(s_rpi_wifi_ssid) : "";
    const char *pass = s_rpi_wifi_pass ? lv_textarea_get_text(s_rpi_wifi_pass) : "";
    if (ssid[0] && s_rpi_wifi_sw) {
        lv_obj_add_state(s_rpi_wifi_sw, LV_STATE_CHECKED);
    }
    bool en = s_rpi_wifi_sw ? lv_obj_has_state(s_rpi_wifi_sw, LV_STATE_CHECKED) : false;
    rpi_wifi_sta_apply(en, ssid, pass);
    rpi_wifi_ip_refresh_cb(NULL);
}

static void rpi_wifi_cleanup_cb(lv_event_t *e)
{
    (void)e;
    rpi_wifi_kb_close();
    rpi_wifi_scan_close();
    if (s_rpi_wifi_tmr) {
        lv_timer_del(s_rpi_wifi_tmr);
        s_rpi_wifi_tmr = NULL;
    }
    s_rpi_wifi_sw = NULL;
    s_rpi_wifi_ssid = NULL;
    s_rpi_wifi_pass = NULL;
    s_rpi_wifi_ip_lbl = NULL;
    s_rpi_can_lbl = NULL;
}
#endif
LV_FONT_DECLARE(lv_font_Orbitron_SemiBold_18)
/* The amber and twin-arc dashboards are authored at 800Р“вЂ”480; the 480Р“вЂ”480 S3
 * project has no dashboard_Amber widgets and no room for the wide layouts,
 * so those theme modules are excluded there. */
#ifdef SVD_WIDE_UI
#include "theme_dashboard_amber.h"
#include "theme_arc.h"
#include "theme_sps_hud.h"
#endif

/* The 480x480 project's gui_guider.h only declares the faces its screens
 * use; the cockpit battery readout needs the 64 px face on every board. */
LV_FONT_DECLARE(lv_font_Antonio_Regular_64)

/* Cached display values exposed to readers outside the LVGL thread (e.g. the
 * AA video overlay running on the H.264 decoder task). Mirror what the user
 * sees on the cockpit so AA HUD and dashboard agree, including demo-mode
 * values. Atomic so the decoder can read without taking the LVGL lock. */
static _Atomic int s_cockpit_speed_value;
static _Atomic int s_cockpit_battery_proc_value;

int cockpit_get_speed_value(void)        { return atomic_load(&s_cockpit_speed_value); }
int cockpit_get_battery_proc_value(void) { return atomic_load(&s_cockpit_battery_proc_value); }

/* Bumped by dashboard_units_changed() whenever the km/miles toggle flips.
 * The update_* setters dedup on (value, epoch) so a units change forces a
 * re-format on the next push even though the canonical value is unchanged.
 * Single-threaded with the setters (all run on the LVGL task), plain int. */
static int s_units_epoch = 0;

#ifdef LV_REALDEVICE
#include "vesc_limits.h"
#include "vesc_battery_calc.h"
#include "vesc_head2.h"
#include "app_fs.h"
#if CONFIG_IDF_TARGET_ESP32P4
#include "esp_partition.h"
#endif
#include "vesc_can/comm_can.h"
#include "vesc_can/vesc_link.h"
#endif

/* Android Auto exists only on the P4 head units: the S3 dashboard board has no
 * AA stack at all (CONFIG_AA_ENABLE depends on the P4), no BT agent to page a
 * phone with, and its 3-finger gesture can only ever bring up the navigator РІР‚вЂќ
 * ui_mode's phone_mode() does not even read the setting there. Offering the
 * choice anyway left two rows in Settings that did nothing. The simulator
 * draws the P4 panel, so it keeps them. */
#if !defined(LV_REALDEVICE) || CONFIG_AA_ENABLE
#define UI_HAS_ANDROID_AUTO 1
#else
#define UI_HAS_ANDROID_AUTO 0
#endif

int cruise_active = 0;

/*********************
 *      DEFINES
 *********************/

/**********************
 *      TYPEDEFS
 **********************/

/**********************
 *  STATIC PROTOTYPES
 **********************/

/**********************
 *  STATIC VARIABLES
 **********************/

extern lv_ui guider_ui;

/* Numeric field: a plain centred label paired with +/- buttons. Replaces the
 * built-in lv_spinbox, which had an editor-style border/cursor we didn't want
 * (the value never gets typed in РІР‚вЂќ it's always driven by the buttons). */
typedef struct num_field {
    int value;
    int min, max, step;
    int decimals;          /* 0 РІвЂ вЂ™ "%d", 1 РІвЂ вЂ™ "%d.%d" */
    lv_obj_t *label;
    void (*on_change)(struct num_field *f);
} num_field_t;

static num_field_t s_battery_capacity_field;
static num_field_t s_power_max_field;
static num_field_t s_voltage_offset_field;
static num_field_t s_voltage_multiplier_field;
static num_field_t s_clock_hour_field;
static num_field_t s_clock_min_field;

static void num_field_refresh(num_field_t *f) {
    if (!f->label) return;
    char buf[16];
    if (f->decimals == 1) {
        int v = f->value;
        int sign = v < 0 ? -1 : 1;
        v *= sign;
        snprintf(buf, sizeof buf, "%s%d.%d", sign < 0 ? "-" : "", v / 10, v % 10);
    } else if (f->decimals == 2) {
        int v = f->value;
        int sign = v < 0 ? -1 : 1;
        v *= sign;
        snprintf(buf, sizeof buf, "%s%d.%02d", sign < 0 ? "-" : "", v / 100, v % 100);
    } else {
        snprintf(buf, sizeof buf, "%d", f->value);
    }
    lv_label_set_text(f->label, buf);
}

static void num_field_set(num_field_t *f, int v) {
    if (v < f->min) v = f->min;
    if (v > f->max) v = f->max;
    if (v == f->value) return;
    f->value = v;
    num_field_refresh(f);
    if (f->on_change) f->on_change(f);
}

static void num_field_inc(num_field_t *f) { num_field_set(f, f->value + f->step); }
static void num_field_dec(num_field_t *f) { num_field_set(f, f->value - f->step); }

/* Shared +/- button pacing. Returns how many steps this event is worth:
 * one per short click, then РІР‚вЂќ while the button is held РІР‚вЂќ one per LVGL
 * long-press repeat (every LV_INDEV_DEF_LONG_PRESS_REP_TIME = 100 ms),
 * accelerating to 5 after ~2 s and 20 after ~5 s so wide ranges like the
 * battery-capacity 10..2000 stay crossable in seconds. A single repeat
 * counter is enough: one finger holds one button at a time, and PRESSED
 * resets it on every new touch anyway. Callers that must not skip values
 * (clock wrap) just treat any non-zero return as one step. */
static int step_btn_steps(lv_event_t *e) {
    static int rep;
    switch (lv_event_get_code(e)) {
    case LV_EVENT_PRESSED:
        rep = 0;
        return 0;
    case LV_EVENT_SHORT_CLICKED:
        return 1;
    case LV_EVENT_LONG_PRESSED_REPEAT:
        rep++;
        if (rep > 50) return 20;
        if (rep > 20) return 5;
        return 1;
    default:
        return 0;
    }
}

/* Compact settings layout: one row per setting, heading on the left,
 * controls clustered on the right edge.
 *
 * Column anchors were measured against the 800-wide panel. The same code also
 * lays out the square 480x480 board (see ui_geom.h), where a literal 730 is
 * simply off the screen РІР‚вЂќ so anything that hangs off the right margin is
 * expressed as a distance from it. The value field and its +/- buttons keep
 * their pixel size (they hold a number in a fixed font); only their x moves. */
#define SETTINGS_NARROW       (UI_W < 640)
#define SETTINGS_SIDEBAR_W    (SETTINGS_NARROW ? 0 : 184)
#define SETTINGS_HEADER_H     (SETTINGS_NARROW ? 48 : 54)
#define SETTINGS_CONTENT_W    (UI_W - SETTINGS_SIDEBAR_W)
#define SETTINGS_MARGIN       18
#define SETTINGS_WIDE_X       (SETTINGS_NARROW ? UI_SX(400) : 284)
#define SETTINGS_WIDE_W       (SETTINGS_CONTENT_W - SETTINGS_WIDE_X - 14)
#define SETTINGS_FULL_W       (SETTINGS_CONTENT_W - 2 * SETTINGS_MARGIN)
#define SETTINGS_SWITCH_X     (SETTINGS_CONTENT_W - SETTINGS_SW_W - 14)

/* Control sizes. */
#define SETTINGS_CTRL_H       (SETTINGS_NARROW ? 40 : 46)
#define SETTINGS_SW_W         (SETTINGS_NARROW ? 50 : 58)
#define SETTINGS_SW_H         (SETTINGS_NARROW ? 26 : 30)
#define SETTINGS_STEP_W       (SETTINGS_NARROW ? 104 : 120)

#define SETTINGS_ROW_H        60
#define SETTINGS_BTN_W        (SETTINGS_NARROW ? 48 : 54)
#define SETTINGS_VAL_W        (SETTINGS_NARROW ? 84 : 92)
#define SETTINGS_PLUS_X       (SETTINGS_CONTENT_W - SETTINGS_BTN_W - 14)
#define SETTINGS_VAL_X        (SETTINGS_PLUS_X - SETTINGS_VAL_W - 8)
#define SETTINGS_MINUS_X      (SETTINGS_VAL_X - SETTINGS_BTN_W - 8)

/* "Open" buttons on the rows that lead to a sub-screen. */
#define SETTINGS_OPEN_W       (SETTINGS_NARROW ? 150 : 176)
#define SETTINGS_OPEN_X       (SETTINGS_CONTENT_W - SETTINGS_OPEN_W - 14)

/* System actions stay in one row on wide and narrow layouts. */
#define SETTINGS_ACTION_GAP   (SETTINGS_NARROW ? 8 : 12)
#define SETTINGS_ACTION_W     ((SETTINGS_FULL_W - 3 * SETTINGS_ACTION_GAP) / 4)
#define SETTINGS_ACTION_X(i)  (SETTINGS_MARGIN + (i) * (SETTINGS_ACTION_W + SETTINGS_ACTION_GAP))

static lv_obj_t *settings_step_btn_create(lv_obj_t *parent, int x, int y,
                                          const char *glyph, uint32_t bg_color,
                                          lv_event_cb_t cb) {
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, glyph);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, SETTINGS_BTN_W, SETTINGS_CTRL_H);
    (void)bg_color;
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x141820), 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x252C38), LV_STATE_PRESSED);
    lv_obj_set_style_text_color(btn, lv_color_hex(0xF4F7FA), 0);
    lv_obj_set_style_text_font(btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(btn, 6, 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(0x2A313D), 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    /* SHORT_CLICKED + LONG_PRESSED_REPEAT (not CLICKED: it also fires on
     * release after a hold, which would add one extra step) РІР‚вЂќ hold-to-repeat
     * via step_btn_steps(). PRESSED only resets its accel counter. */
    lv_obj_add_event_cb(btn, cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_LONG_PRESSED_REPEAT, NULL);
    return btn;
}

static void settings_value_label_init(lv_obj_t *parent, num_field_t *f,
                                      int y, uint32_t text_color) {
    f->label = lv_label_create(parent);
    lv_obj_set_pos(f->label, SETTINGS_VAL_X, y);
    lv_obj_set_size(f->label, SETTINGS_VAL_W, SETTINGS_CTRL_H);
    lv_obj_set_style_text_color(f->label, lv_color_hex(text_color), 0);
    lv_obj_set_style_text_font(f->label, UI_FONT_MENU, 0);
    lv_obj_set_style_text_align(f->label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_top(f->label, 11, 0);
    num_field_refresh(f);
}

/* Pick the largest font whose widest option still fits the closed dropdown.
 * "Direct from Controller" needs ~250 px at font 24, and on a 480-wide panel
 * the value column is 230 РІР‚вЂќ LVGL then clips the text mid-word, inside the
 * widget, where neither an overflow check nor a glance at the row notices it.
 * lv_txt_get_size measures the longest line of a multi-line string, which is
 * exactly the option list. */
void ui_dropdown_fit_font(lv_obj_t *dd)
{
    /* Not static: UI_FONT_MENU asks the display how wide it is, so the ladder
     * is built per call. On the narrow panel its first rung is already the
     * 20 px face, which makes the first two rungs the same size РІР‚вЂќ harmless,
     * the loop simply settles on it one step sooner. */
    /* The bottom rung is LVGL's own default face, which is what an unstyled
     * dropdown was already drawing with: without it, fitting a font could hand
     * a narrow dropdown the *wider* Medium 16 and clip an option that used to
     * fit. */
    const lv_font_t *const sizes[] = {
        UI_FONT_MENU, &lv_font_Orbitron_SemiBold_16, &lv_font_Orbitron_SemiBold_14,
        &lv_font_Orbitron_SemiBold_12,
    };
    const char *opts = lv_dropdown_get_options(dd);
    if (!opts) return;
    /* Room for the arrow symbol and the widget's own padding. */
    const lv_coord_t avail = lv_obj_get_width(dd) - 44;
    const lv_font_t *font = sizes[sizeof sizes / sizeof sizes[0] - 1];
    for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        lv_point_t need;
        lv_txt_get_size(&need, opts, sizes[i], 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (need.x <= avail) { font = sizes[i]; break; }
    }
    lv_obj_set_style_text_font(dd, font, 0);
}

/* A grey note explaining what the switch on the right of the row does.
 *
 * At 800 px it sits between the caption and the switch, where it was drawn.
 * At 480 there is no such gap: the caption reaches past the point the note
 * starts at, and since the note is created later it is drawn on top РІР‚вЂќ
 * "Restart required" landed across "VESC Emulator", and "Reconnect to last
 * phone on power-on" across "AA Auto-Connect", both of them legible only as a
 * smear. Scaling the x down does not help, because what is short of room is
 * the row, not the note.
 *
 * So on a narrow panel the note goes under its caption instead, running the
 * full width up to the switch. That is more room than it ever had at 800, so
 * the text arrives whole rather than dotted, and it still clears the next row:
 * the caption ends around y+37 of a 60 px row and one line of the note runs to
 * about y+54. */
static void settings_hint_place(lv_obj_t *lbl, int x_at_design, int y)
{
    (void)x_at_design;
    lv_coord_t x = SETTINGS_MARGIN;
    lv_obj_set_pos(lbl, x, y + 22);
    lv_obj_set_width(lbl, SETTINGS_SWITCH_X - x - 10);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0x6B7485), 0);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
}

/* The caption of a settings row.
 *
 * Bounded, and measured: at 800 px there is room for "Battery Calculation:"
 * in montserrat 24 before the dropdown starts, and at 480 there is not РІР‚вЂќ the
 * caption used to carry on underneath the control, which is drawn later and
 * therefore wins. The font steps down (24 РІвЂ вЂ™ 20 РІвЂ вЂ™ 16) until the text actually
 * fits the room the row leaves it РІР‚вЂќ "Battery Capacity (Ah):" needs 239 px at
 * 24 and 217 at 20, while a 480-wide panel has 204 before the minus button РІР‚вЂќ
 * and whatever still does not fit at 16 is dotted, which at least reads as
 * truncation rather than as a bug. */
#include "pal_nor.h"
#if defined(TF811_PORT)
#include "pal_touch_test.h"
static lv_obj_t *tt_root, *tt_dots[9], *tt_cursor, *tt_readout, *tt_count;
static unsigned tt_hits;
static lv_obj_t *tt_canvas;
static lv_color_t *tt_pixels;
static int tt_prev_x=-1,tt_prev_y=-1;
static void tt_trace(int x,int y,bool start) {
    if(!tt_pixels || x<0 || y<0 || x>=800 || y>=480)return;
    int x0=start||tt_prev_x<0?x:tt_prev_x, y0=start||tt_prev_y<0?y:tt_prev_y;
    int dx=x-x0,dy=y-y0,n=abs(dx)>abs(dy)?abs(dx):abs(dy);
    if(!n)n=1;
    lv_color_t c=lv_color_hex(0x33e6bf);
    for(int k=0;k<=n;k++){
        int cx=x0+dx*k/n,cy=y0+dy*k/n;
        for(int j=-1;j<=1;j++)for(int i=-1;i<=1;i++)
            if((unsigned)(cx+i)<800 && (unsigned)(cy+j)<480)
                tt_pixels[(cy+j)*800+cx+i]=c;
    }
    lv_area_t dirty={LV_MIN(x,x0)-1,LV_MIN(y,y0)-1,LV_MAX(x,x0)+1,LV_MAX(y,y0)+1};
    lv_obj_invalidate_area(tt_canvas,&dirty);
    tt_prev_x=x;tt_prev_y=y;
}
static void tt_free_pixels(lv_event_t *e){
    free(lv_event_get_user_data(e));
}

static int tt_pos_x(int i) {return 40 + (i%3)*359;}
static int tt_pos_y(int i) {return 36 + (i/3)*203;}
static void tt_reset(lv_event_t *e) {
    (void)e;
    tt_hits=0;
    tt_prev_x=tt_prev_y=-1;
    if(tt_pixels){
        lv_canvas_fill_bg(tt_canvas,lv_color_hex(0x081320),LV_OPA_COVER);
        lv_obj_invalidate(tt_canvas);
    }
    for(int i=0;i<9;i++)lv_obj_set_style_border_color(tt_dots[i],lv_color_hex(0x33b8ff),0);
    lv_obj_add_flag(tt_cursor,LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(tt_count,"Touch test    0 / 9");
    lv_label_set_text(tt_readout,"Drag to draw. Reset clears traces.");
}
static void tt_close(lv_event_t *e) {
    (void)e;
    pal_touch_test_set(false);
    lv_obj_del_async(tt_root);
    tt_root=NULL;
}
static lv_obj_t *tt_shape(lv_obj_t *parent,int x,int y,int w,int h,uint32_t color){
    lv_obj_t *o=lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_clear_flag(o,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(o,w,h);lv_obj_set_pos(o,x,y);
    lv_obj_set_style_bg_opa(o,LV_OPA_COVER,0);
    lv_obj_set_style_bg_color(o,lv_color_hex(color),0);
    return o;
}
static void tt_event(lv_event_t *e){
    lv_event_code_t code=lv_event_get_code(e);
    if(code!=LV_EVENT_PRESSED && code!=LV_EVENT_PRESSING)return;
    lv_indev_t *in=lv_indev_get_act(); if(!in)return;
    lv_point_t pt;lv_indev_get_point(in,&pt);
    tt_trace(pt.x,pt.y,code==LV_EVENT_PRESSED);
    int rx,ry;pal_touch_test_raw(&rx,&ry);
    int idx=0,best=1000000;
    for(int i=0;i<9;i++){
        int dx=pt.x-tt_pos_x(i),dy=pt.y-tt_pos_y(i),d=dx*dx+dy*dy;
        if(d<best){idx=i;best=d;}
    }
    int dx=pt.x-tt_pos_x(idx),dy=pt.y-tt_pos_y(idx);
    if(code==LV_EVENT_PRESSED){
        fprintf(stderr,"touch-test: raw=%d,%d ui=%d,%d target=%d delta=%d,%d\n",rx,ry,pt.x,pt.y,idx+1,dx,dy);
        if(best<=24*24){
            tt_hits|=1u<<idx;
            lv_obj_set_style_border_color(tt_dots[idx],lv_color_hex(0x38e597),0);
            lv_label_set_text_fmt(tt_count,"Touch test    %d / 9",__builtin_popcount(tt_hits));
        }
    }
    lv_label_set_text_fmt(tt_readout,"Raw %d,%d   UI %d,%d   dX %d   dY %d",rx,ry,pt.x,pt.y,dx,dy);
    lv_obj_set_pos(tt_cursor,pt.x-6,pt.y-6);
    lv_obj_clear_flag(tt_cursor,LV_OBJ_FLAG_HIDDEN);
}
static void tt_open(lv_event_t *e) {
    (void)e;
    if(tt_root)return;
    tt_root=tt_shape(lv_layer_top(),0,0,800,480,0x081320);
    tt_pixels=malloc(800*480*sizeof(lv_color_t));
    if(tt_pixels){
        tt_canvas=lv_canvas_create(tt_root);
        lv_canvas_set_buffer(tt_canvas,tt_pixels,800,480,LV_IMG_CF_TRUE_COLOR);
        lv_obj_set_pos(tt_canvas,0,0);
        lv_obj_clear_flag(tt_canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(tt_canvas,tt_free_pixels,LV_EVENT_DELETE,tt_pixels);
    }
    lv_obj_add_flag(tt_root,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tt_root,tt_event,LV_EVENT_ALL,NULL);
    for(int i=0;i<9;i++){
        int x=tt_pos_x(i),y=tt_pos_y(i);
        lv_obj_t *o=tt_dots[i]=tt_shape(tt_root,x-25,y-25,51,51,0x10283d);
        lv_obj_set_style_radius(o,LV_RADIUS_CIRCLE,0);
        lv_obj_set_style_border_width(o,3,0);
        tt_shape(tt_root,x-13,y-1,27,3,0xe6f6ff);
        tt_shape(tt_root,x-1,y-13,3,27,0xe6f6ff);
    }
    tt_count=lv_label_create(tt_root);
    lv_obj_set_style_text_font(tt_count,&lv_font_montserrat_24,0);
    lv_obj_set_style_text_color(tt_count,lv_color_hex(0xffffff),0);
    lv_obj_align(tt_count,LV_ALIGN_TOP_MID,0,91);
    tt_readout=lv_label_create(tt_root);
    lv_obj_set_style_text_font(tt_readout,&lv_font_montserrat_20,0);
    lv_obj_set_style_text_color(tt_readout,lv_color_hex(0xc6deec),0);
    lv_obj_align(tt_readout,LV_ALIGN_TOP_MID,0,146);
    for(int i=0;i<2;i++){
        lv_obj_t *b=lv_btn_create(tt_root);
        lv_obj_set_size(b,156,56);lv_obj_set_pos(b,227+i*190,322);
        lv_obj_set_style_bg_color(b,lv_color_hex(i?0x006cb5:0x274159),0);
        lv_obj_t *l=lv_label_create(b);lv_label_set_text(l,i?"Back":"Reset");lv_obj_center(l);
        lv_obj_add_event_cb(b,i?tt_close:tt_reset,LV_EVENT_CLICKED,NULL);
    }
    tt_cursor=tt_shape(tt_root,0,0,13,13,0xff9835);
    lv_obj_set_style_radius(tt_cursor,LV_RADIUS_CIRCLE,0);
    tt_reset(NULL);pal_touch_test_set(true);
}
#endif
#if defined(TF811_PORT)
static void nor_result_close(lv_event_t *e) {
    lv_msgbox_close(lv_event_get_current_target(e));
}
static void nor_notice(const char *msg) {
    static const char *btns[]={"OK",""};
    lv_obj_t *box=lv_msgbox_create(NULL,"NOR flash",msg,btns,false);
    lv_obj_center(box);
    lv_obj_add_event_cb(box,nor_result_close,LV_EVENT_VALUE_CHANGED,NULL);
}
static void nor_progress(lv_timer_t *timer) {
    lv_obj_t *box=timer->user_data;
    char status[144];
    int state=pal_nor_poll(status,sizeof status);
    if(state==1) {
        lv_label_set_text(lv_msgbox_get_text(box),status);
        lv_obj_center(box);
        return;
    }
    lv_timer_del(timer);
    lv_msgbox_close(box);
    nor_notice(status);
}
static void nor_confirm(lv_event_t *e) {
    lv_obj_t *box=lv_event_get_current_target(e);
    bool write=lv_msgbox_get_active_btn(box)==1;
    lv_msgbox_close(box);
    if(!write) return;
    if(!pal_nor_begin()) {nor_notice("Use the TF811 installer SD card.");return;}
    box=lv_msgbox_create(NULL,"Keep power connected","Checking image...",NULL,false);
    lv_obj_center(box);
    lv_timer_create(nor_progress,250,box);
}
static void nor_open(lv_event_t *e) {
    (void)e;
    static const char *btns[]={"Cancel","Install",""};
    lv_obj_t *box=lv_msgbox_create(NULL,"Install to NOR?",
        "Replace internal firmware? Settings are kept. Keep power connected.",btns,false);
    lv_obj_center(box);
    lv_obj_add_event_cb(box,nor_confirm,LV_EVENT_VALUE_CHANGED,NULL);
}
#endif
static lv_obj_t *settings_heading_create(lv_obj_t *parent, int y, const char *text) {
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_pos(lbl, SETTINGS_MARGIN, y + 15);
    /* The leftmost thing any row puts on the right: a wide dropdown, or the
     * "-" of a value stepper, whichever starts sooner. */
    lv_coord_t stop = SETTINGS_WIDE_X < SETTINGS_MINUS_X ? SETTINGS_WIDE_X
                                                         : SETTINGS_MINUS_X;
    const lv_coord_t avail = stop - SETTINGS_MARGIN - 8;
    lv_obj_set_width(lbl, avail);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFFFFF), 0);
    /* Not static: UI_FONT_MENU asks the display how wide it is, so the ladder
     * is built per call. On the narrow panel its first rung is already the
     * 20 px face, which makes the first two rungs the same size РІР‚вЂќ harmless,
     * the loop simply settles on it one step sooner. */
    const lv_font_t *const sizes[] = {
        UI_FONT_MENU, &lv_font_Orbitron_SemiBold_16, &lv_font_Orbitron_SemiBold_14,
    };
    const lv_font_t *font = sizes[sizeof sizes / sizeof sizes[0] - 1];
    for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        lv_point_t need;
        lv_txt_get_size(&need, text, sizes[i], 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (need.x <= avail) { font = sizes[i]; break; }
    }
    lv_obj_set_style_text_font(lbl, font, 0);
    /* Crisp SPS HUD 1px horizontal row divider. */
    lv_obj_t *sep = lv_obj_create(parent);
    lv_obj_set_pos(sep, SETTINGS_MARGIN, y + SETTINGS_ROW_H - 1);
    lv_obj_set_size(sep, SETTINGS_FULL_W, 1);
    lv_obj_set_style_bg_color(sep, lv_color_hex(0x181D26), 0);
    lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sep, 0, 0);
    lv_obj_set_style_pad_all(sep, 0, 0);
    lv_obj_clear_flag(sep, LV_OBJ_FLAG_SCROLLABLE);
    return lbl;
}

/* ---- Settings tabs ----
 *
 * The settings used to be one 2000-pixel scroll: CAN ids, then the theme, then
 * the battery, then wheel size, then the file browser. Finding anything meant
 * remembering roughly how far down it was. Four pages instead, each a short
 * scroll of related rows, with a strip of tab buttons under the exit button.
 *
 * Deliberately cheap: the rows below are still absolutely positioned the way
 * they were, they are just parented to a page instead of to the screen, and
 * y_pos restarts per page. Switching a tab only flips the HIDDEN flag - every
 * page is built once, when the screen is. */
typedef enum {
    SETTINGS_TAB_CONNECTION = 0,   /* VESC link, phone */
    SETTINGS_TAB_DISPLAY,          /* theme, brightness, units, orientation */
    SETTINGS_TAB_BIKE,             /* battery, wheel, poles, assist */
    SETTINGS_TAB_SYSTEM,           /* clock, files, logs, reset, versions */
    SETTINGS_TAB_COUNT,
} settings_tab_t;

#define SETTINGS_PAGE_TOP_PAD  8
#define SETTINGS_TABBAR_Y      (SETTINGS_HEADER_H + 6)
#define SETTINGS_TABBAR_H      36
#define SETTINGS_PAGE_Y        (SETTINGS_NARROW ? (SETTINGS_TABBAR_Y + SETTINGS_TABBAR_H + 6) : SETTINGS_HEADER_H)

static lv_obj_t *s_settings_pages[SETTINGS_TAB_COUNT];
static lv_obj_t *s_settings_tabs[SETTINGS_TAB_COUNT];
static lv_obj_t *s_settings_tab_lbls[SETTINGS_TAB_COUNT];
static lv_obj_t *s_settings_tab_icos[SETTINGS_TAB_COUNT];

static void settings_tab_show(int which)
{
    for (int i = 0; i < SETTINGS_TAB_COUNT; i++) {
        if (!s_settings_pages[i]) continue;
        bool active = (i == which);
        if (active) lv_obj_clear_flag(s_settings_pages[i], LV_OBJ_FLAG_HIDDEN);
        else        lv_obj_add_flag(s_settings_pages[i], LV_OBJ_FLAG_HIDDEN);
        if (!s_settings_tabs[i]) continue;
        /* SPS HUD signature: solid pure white active tab with black text/icon,
         * dark charcoal inactive tab with muted slate text/icon. */
        lv_obj_set_style_bg_color(s_settings_tabs[i],
                                  lv_color_hex(active ? 0xFFFFFF : 0x0E1116), 0);
        lv_obj_set_style_border_color(s_settings_tabs[i],
                                      lv_color_hex(active ? 0xFFFFFF : 0x1E242E), 0);
        if (s_settings_tab_lbls[i]) {
            lv_obj_set_style_text_color(s_settings_tab_lbls[i],
                                        lv_color_hex(active ? 0x08090C : 0x8A94A6), 0);
        }
        if (s_settings_tab_icos[i]) {
            lv_obj_set_style_img_recolor(s_settings_tab_icos[i],
                                         lv_color_hex(active ? 0x08090C : 0x8A94A6), 0);
        }
    }
}

static void settings_tab_event_cb(lv_event_t *e)
{
    settings_tab_show((int)(intptr_t)lv_event_get_user_data(e));
}

static void settings_tabs_build(lv_obj_t *screen)
{
    static const char *names[SETTINGS_TAB_COUNT] = {
        "Connection", "Display", "Bike", "System",
    };
    static const lv_img_dsc_t *icons[SETTINGS_TAB_COUNT] = {
        &sps_icon_link, &sps_icon_display, &sps_icon_bike, &sps_icon_system,
    };

    /* SPS HUD OLED black screen surface + Orbitron default font (overrides
     * GUI Guider's screen-level Montserrat so every button & child label inherits Orbitron). */
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x08090C), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(screen, &lv_font_Orbitron_SemiBold_14, 0);

    lv_obj_t *hdr_lbl = lv_label_create(screen);
    lv_label_set_text(hdr_lbl, "SETTINGS");
    lv_obj_set_pos(hdr_lbl, 18, SETTINGS_NARROW ? 13 : 16);
    lv_obj_set_style_text_font(hdr_lbl, &lv_font_Orbitron_SemiBold_18, 0);
    lv_obj_set_style_text_color(hdr_lbl, lv_color_hex(0xF4F7FA), 0);

    lv_obj_t *hdr_line = lv_obj_create(screen);
    lv_obj_set_pos(hdr_line, 0, SETTINGS_HEADER_H - 1);
    lv_obj_set_size(hdr_line, UI_W, 1);
    lv_obj_set_style_bg_color(hdr_line, lv_color_hex(0x1E242E), 0);
    lv_obj_set_style_bg_opa(hdr_line, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(hdr_line, 0, 0);
    lv_obj_set_style_pad_all(hdr_line, 0, 0);
    lv_obj_clear_flag(hdr_line, LV_OBJ_FLAG_SCROLLABLE);

    if (!SETTINGS_NARROW) {
        /* Vertical sidebar separator matching the video's left-nav layout. */
        lv_obj_t *vsep = lv_obj_create(screen);
        lv_obj_set_pos(vsep, SETTINGS_SIDEBAR_W - 1, SETTINGS_HEADER_H);
        lv_obj_set_size(vsep, 1, UI_H - SETTINGS_HEADER_H);
        lv_obj_set_style_bg_color(vsep, lv_color_hex(0x1E242E), 0);
        lv_obj_set_style_bg_opa(vsep, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(vsep, 0, 0);
        lv_obj_set_style_pad_all(vsep, 0, 0);
        lv_obj_clear_flag(vsep, LV_OBJ_FLAG_SCROLLABLE);
    }

    const int gap = 6, x0 = 14;
    const int nw = (UI_W - 2 * x0 - (SETTINGS_TAB_COUNT - 1) * gap) / SETTINGS_TAB_COUNT;

    for (int i = 0; i < SETTINGS_TAB_COUNT; i++) {
        lv_obj_t *b = lv_btn_create(screen);
        lv_obj_set_style_radius(b, 6, 0);
        lv_obj_set_style_border_width(b, 1, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_set_style_pad_all(b, 0, 0);

        if (!SETTINGS_NARROW) {
            lv_obj_set_pos(b, 12, SETTINGS_HEADER_H + 14 + i * 56);
            lv_obj_set_size(b, SETTINGS_SIDEBAR_W - 24, 48);

            lv_obj_t *ico = lv_img_create(b);
            lv_img_set_src(ico, icons[i]);
            lv_obj_set_pos(ico, 14, 14);
            lv_obj_set_style_img_recolor_opa(ico, LV_OPA_COVER, 0);
            s_settings_tab_icos[i] = ico;

            lv_obj_t *l = lv_label_create(b);
            lv_label_set_text(l, names[i]);
            lv_obj_set_pos(l, 42, 14);
            lv_obj_set_style_text_font(l, &lv_font_Orbitron_SemiBold_14, 0);
            s_settings_tab_lbls[i] = l;
        } else {
            lv_obj_set_pos(b, x0 + i * (nw + gap), SETTINGS_TABBAR_Y);
            lv_obj_set_size(b, nw, SETTINGS_TABBAR_H);
            s_settings_tab_icos[i] = NULL;

            lv_obj_t *l = lv_label_create(b);
            lv_label_set_text(l, names[i]);
            lv_obj_set_style_text_font(l, &lv_font_Orbitron_SemiBold_14, 0);
            lv_obj_center(l);
            s_settings_tab_lbls[i] = l;
        }

        lv_obj_add_event_cb(b, settings_tab_event_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        s_settings_tabs[i] = b;

        lv_obj_t *pg = lv_obj_create(screen);
        lv_obj_set_pos(pg, SETTINGS_SIDEBAR_W, SETTINGS_PAGE_Y);
        lv_obj_set_size(pg, SETTINGS_CONTENT_W, UI_H - SETTINGS_PAGE_Y);
        lv_obj_set_style_bg_opa(pg, 0, 0);
        lv_obj_set_style_border_width(pg, 0, 0);
        lv_obj_set_style_pad_all(pg, 0, 0);
        lv_obj_set_scroll_dir(pg, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(pg, LV_SCROLLBAR_MODE_AUTO);
        s_settings_pages[i] = pg;
    }
    settings_tab_show(SETTINGS_TAB_CONNECTION);
}

/* Switch the row builder to another page.
 *
 * Each page keeps its OWN vertical cursor, because the blocks below are still
 * in their original source order and a page is therefore visited more than
 * once РІР‚вЂќ Connection is opened for the VESC link row, left for Display, and
 * returned to for the phone rows. Resetting y_pos on every switch (the first
 * version of this) restarted each page from the top, and the second and third
 * visits drew straight on top of the first: three settings in one row. */
#define SETTINGS_GROUP(tab)  do {                                   \
        s_page_y[s_page_cur] = y_pos;                               \
        s_page_cur = (tab);                                         \
        parent     = s_settings_pages[s_page_cur];                  \
        y_pos      = s_page_y[s_page_cur];                          \
    } while (0)

// Settings UI objects (dynamically created)
static lv_obj_t *settings_theme_dropdown = NULL;
static lv_obj_t *settings_theme_label = NULL;
/* Odometer row caption РІР‚вЂќ refreshed by settings_odometer_refresh() after the
 * "Set" dialog re-bases the lifetime total. */
static lv_obj_t *settings_odometer_label = NULL;
static lv_obj_t *settings_splash_loops_dropdown = NULL;
static lv_obj_t *settings_splash_loops_label = NULL;
#if UI_HAS_ANDROID_AUTO
static lv_obj_t *settings_phone_screen_dropdown = NULL;
static lv_obj_t *settings_phone_screen_label = NULL;
#endif
static lv_obj_t *settings_display_flip_switch = NULL;
static lv_obj_t *settings_display_flip_label = NULL;
static lv_obj_t *settings_brightness_slider = NULL;
static lv_obj_t *settings_brightness_label = NULL;
static lv_obj_t *settings_battery_capacity_label = NULL;
static lv_obj_t *settings_battery_capacity_plus_btn = NULL;
static lv_obj_t *settings_battery_capacity_minus_btn = NULL;
static lv_obj_t *settings_battery_calc_mode_dropdown = NULL;
static lv_obj_t *settings_battery_calc_mode_label = NULL;
static lv_obj_t *settings_show_fps_switch = NULL;
static lv_obj_t *settings_show_fps_label = NULL;
static lv_obj_t *settings_brightness_gesture_switch = NULL;
static lv_obj_t *settings_brightness_gesture_label = NULL;
static lv_obj_t *settings_music_widget_switch = NULL;
static lv_obj_t *settings_music_widget_label = NULL;
static lv_obj_t *settings_music_buttons_switch = NULL;
static lv_obj_t *settings_music_buttons_label = NULL;
static lv_obj_t *settings_demo_mode_switch = NULL;
static lv_obj_t *settings_demo_mode_label = NULL;
static lv_obj_t *settings_vesc_emulator_switch = NULL;
static lv_obj_t *settings_vesc_emulator_label = NULL;
static lv_obj_t *settings_vesc_emulator_hint  = NULL;
#if UI_HAS_ANDROID_AUTO
static lv_obj_t *settings_aa_autoconnect_switch = NULL;
static lv_obj_t *settings_aa_autoconnect_label  = NULL;
static lv_obj_t *settings_aa_autoconnect_hint   = NULL;
#endif
static lv_obj_t *settings_units_switch = NULL;
static lv_obj_t *settings_units_label  = NULL;
static lv_obj_t *settings_units_hint   = NULL;
static lv_obj_t *settings_temp_unit_switch = NULL;
static lv_obj_t *settings_temp_unit_label  = NULL;
static lv_obj_t *settings_temp_unit_hint   = NULL;
static lv_obj_t *settings_wheel_diameter_spinbox = NULL;
static lv_obj_t *settings_wheel_diameter_label = NULL;
static lv_obj_t *settings_wheel_diameter_plus_btn = NULL;
static lv_obj_t *settings_wheel_diameter_minus_btn = NULL;
static lv_obj_t *settings_motor_poles_spinbox = NULL;
static lv_obj_t *settings_motor_poles_label = NULL;
static lv_obj_t *settings_motor_poles_plus_btn = NULL;
static lv_obj_t *settings_motor_poles_minus_btn = NULL;
static lv_obj_t *settings_power_max_label = NULL;
static lv_obj_t *settings_power_max_plus_btn = NULL;
static lv_obj_t *settings_power_max_minus_btn = NULL;
static lv_obj_t *settings_clock_heading_label = NULL;
static lv_obj_t *settings_clock_h_plus_btn = NULL;
static lv_obj_t *settings_clock_h_minus_btn = NULL;
static lv_obj_t *settings_clock_m_plus_btn = NULL;
static lv_obj_t *settings_clock_m_minus_btn = NULL;
static lv_obj_t *settings_clock_colon_label = NULL;
static lv_obj_t *settings_reset_button = NULL;
static lv_obj_t *settings_reset_trip_button = NULL;
static lv_obj_t *settings_info_label = NULL;

// VESC Limits UI objects
static lv_obj_t *settings_limits_title_label = NULL;
static lv_obj_t *settings_read_limits_btn = NULL;
static lv_obj_t *settings_motor_current_spinbox = NULL;
static lv_obj_t *settings_motor_current_label = NULL;
static lv_obj_t *settings_motor_current_plus_btn = NULL;
static lv_obj_t *settings_motor_current_minus_btn = NULL;
static lv_obj_t *settings_battery_current_spinbox = NULL;
static lv_obj_t *settings_battery_current_label = NULL;
static lv_obj_t *settings_battery_current_plus_btn = NULL;
static lv_obj_t *settings_battery_current_minus_btn = NULL;
static lv_obj_t *settings_erpm_max_spinbox = NULL;
static lv_obj_t *settings_erpm_max_label = NULL;
static lv_obj_t *settings_erpm_max_plus_btn = NULL;
static lv_obj_t *settings_erpm_max_minus_btn = NULL;
static lv_obj_t *settings_apply_limits_btn = NULL;
static lv_obj_t *settings_limits_status_label = NULL;
/**
 * Create a demo application
 */

/* ============ Cockpit bars ============================================ */
/* Repaints segments of a vertical bar (battery / power).
 * segs[0] is the topmost segment, segs[count-1] is the bottommost;
 * fill goes from bottom to top. `filled` is the number of lit segments. */
#define COCKPIT_BG_2     lv_color_hex(0x161B1E)
#define COCKPIT_ACCENT   lv_color_hex(0xB6FF2E)
#define COCKPIT_WARN     lv_color_hex(0xFFB02E)
#define COCKPIT_DANGER   lv_color_hex(0xFF3B30)
#define COCKPIT_REGEN    lv_color_hex(0x2EB6FF)  /* cyan, regen / negative power */
#define COCKPIT_MUTED    lv_color_hex(0x8A9499)  /* no reading / N/A */

static lv_color_t cockpit_battery_color(int pct)
{
    if (pct > 50) return COCKPIT_ACCENT;
    if (pct > 20) return COCKPIT_WARN;
    return COCKPIT_DANGER;
}

static void cockpit_paint_v_bar(lv_obj_t **segs, int count, int filled, lv_color_t color)
{
    if (filled < 0) filled = 0;
    if (filled > count) filled = count;
    for (int i = 0; i < count; i++) {
        bool on = (count - 1 - i) < filled;
        lv_obj_set_style_bg_color(segs[i], on ? color : COCKPIT_BG_2, LV_PART_MAIN);
    }
}

static void cockpit_paint_battery_bar(int pct)
{
    lv_obj_t *segs[14] = {
        guider_ui.dashboard_Classic_batt_seg_00, guider_ui.dashboard_Classic_batt_seg_01,
        guider_ui.dashboard_Classic_batt_seg_02, guider_ui.dashboard_Classic_batt_seg_03,
        guider_ui.dashboard_Classic_batt_seg_04, guider_ui.dashboard_Classic_batt_seg_05,
        guider_ui.dashboard_Classic_batt_seg_06, guider_ui.dashboard_Classic_batt_seg_07,
        guider_ui.dashboard_Classic_batt_seg_08, guider_ui.dashboard_Classic_batt_seg_09,
        guider_ui.dashboard_Classic_batt_seg_10, guider_ui.dashboard_Classic_batt_seg_11,
        guider_ui.dashboard_Classic_batt_seg_12, guider_ui.dashboard_Classic_batt_seg_13,
    };
    int filled = (pct * 14 + 50) / 100;
    cockpit_paint_v_bar(segs, 14, filled, cockpit_battery_color(pct));
}

static void cockpit_paint_power_bar(float power_kw, float power_max_kw)
{
    lv_obj_t *segs[14] = {
        guider_ui.dashboard_Classic_power_seg_00, guider_ui.dashboard_Classic_power_seg_01,
        guider_ui.dashboard_Classic_power_seg_02, guider_ui.dashboard_Classic_power_seg_03,
        guider_ui.dashboard_Classic_power_seg_04, guider_ui.dashboard_Classic_power_seg_05,
        guider_ui.dashboard_Classic_power_seg_06, guider_ui.dashboard_Classic_power_seg_07,
        guider_ui.dashboard_Classic_power_seg_08, guider_ui.dashboard_Classic_power_seg_09,
        guider_ui.dashboard_Classic_power_seg_10, guider_ui.dashboard_Classic_power_seg_11,
        guider_ui.dashboard_Classic_power_seg_12, guider_ui.dashboard_Classic_power_seg_13,
    };
    if (power_max_kw <= 0.0f) power_max_kw = 4.5f;
    /* Use the absolute value to size the fill, and pick the colour by sign:
     * positive power (drive) РІвЂ вЂ™ accent green, negative (regen) РІвЂ вЂ™ cyan. */
    float ratio = fabsf(power_kw) / power_max_kw;
    if (ratio > 1.0f) ratio = 1.0f;
    int filled = (int)(ratio * 14.0f + 0.5f);
    lv_color_t color = (power_kw < 0.0f) ? COCKPIT_REGEN : COCKPIT_ACCENT;
    cockpit_paint_v_bar(segs, 14, filled, color);
}

/* Speed bar is horizontal, filled left to right. */
static void cockpit_paint_speed_bar(int speed_kmh, int speed_max_kmh)
{
    lv_obj_t *segs[12] = {
        guider_ui.dashboard_Classic_speed_seg_00, guider_ui.dashboard_Classic_speed_seg_01,
        guider_ui.dashboard_Classic_speed_seg_02, guider_ui.dashboard_Classic_speed_seg_03,
        guider_ui.dashboard_Classic_speed_seg_04, guider_ui.dashboard_Classic_speed_seg_05,
        guider_ui.dashboard_Classic_speed_seg_06, guider_ui.dashboard_Classic_speed_seg_07,
        guider_ui.dashboard_Classic_speed_seg_08, guider_ui.dashboard_Classic_speed_seg_09,
        guider_ui.dashboard_Classic_speed_seg_10, guider_ui.dashboard_Classic_speed_seg_11,
    };
    if (speed_max_kmh <= 0) speed_max_kmh = 60;
    int filled = (speed_kmh * 12 + speed_max_kmh / 2) / speed_max_kmh;
    if (filled < 0) filled = 0;
    if (filled > 12) filled = 12;
    for (int i = 0; i < 12; i++) {
        bool on = i < filled;
        lv_obj_set_style_bg_color(segs[i], on ? COCKPIT_ACCENT : COCKPIT_BG_2, LV_PART_MAIN);
    }
}

/* Current power_kW is current * voltage / 1000.
 * update_current() and update_battery_voltage() cache the latest values and
 * call this helper to refresh the Power panel digit and bar. */
static float s_cockpit_last_current_a = 0.0f;
static float s_cockpit_last_voltage_v = 0.0f;

/* Refresh the "X.X KW" label next to the power bar from the current setting.
 * Called on init and from the settings event handlers so the scale label
 * always matches the bar's full-scale value. */
static void cockpit_refresh_power_max_label(void)
{
    if (!guider_ui.dashboard_Classic_power_max_val) return;
    float pmax = settings_wrapper_get_power_max_kw();
    char text[16];
    snprintf(text, sizeof(text), "%.1f KW", pmax);
    lv_label_set_text(guider_ui.dashboard_Classic_power_max_val, text);
}

static void cockpit_update_power(void)
{
    float power_kw = s_cockpit_last_current_a * s_cockpit_last_voltage_v / 1000.0f;
    if (guider_ui.dashboard_Classic_power_value) {
        char text[16];
        snprintf(text, sizeof(text), "%.1f", power_kw);
        lv_label_set_text(guider_ui.dashboard_Classic_power_value, text);
        /* Match the digit colour to the bar РІР‚вЂќ cyan during regen. */
        lv_obj_set_style_text_color(
            guider_ui.dashboard_Classic_power_value,
            (power_kw < 0.0f) ? COCKPIT_REGEN : COCKPIT_ACCENT,
            LV_PART_MAIN);
    }
    cockpit_paint_power_bar(power_kw, settings_wrapper_get_power_max_kw());
}
/* ====================================================================== */

/* set the digital label and steering lamp image style. */
static void set_position_x(void * gui, int32_t temp)
{

}

static void set_position_y(void * gui, int32_t temp)
{
  
}

#ifdef LV_REALDEVICE
/* Global "Formatting backup storage" notice. The trip/backup LittleFS volume is
 * formatted once on first boot (background, on the app_fs task); with flash
 * AUTO_SUSPEND off that stalls rendering, so we draw a full-screen notice on the
 * top layer (above any screen) and flush it BEFORE the freeze deepens. A light
 * lv_timer polls app_fs_state and tears the notice down once mounted. */
static lv_obj_t   *s_fmt_overlay;
static lv_timer_t *s_fmt_overlay_tmr;

static void fmt_overlay_show(void)
{
    if (s_fmt_overlay) return;
    s_fmt_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_fmt_overlay, UI_W, UI_H);
    lv_obj_set_pos(s_fmt_overlay, 0, 0);
    lv_obj_set_style_bg_color(s_fmt_overlay, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_fmt_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_fmt_overlay, 0, 0);
    lv_obj_add_flag(s_fmt_overlay, LV_OBJ_FLAG_CLICKABLE);   /* absorb touches */
    lv_obj_clear_flag(s_fmt_overlay, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *l = lv_label_create(s_fmt_overlay);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, UI_W - 80);
    lv_label_set_text(l, "Formatting backup storage...\n"
                         "One-time setup, please wait (up to ~1 min).\n"
                         "Do not power off.");
    lv_obj_set_style_text_color(l, lv_color_hex(0xFFB02E), 0);
    lv_obj_set_style_text_font(l, UI_FONT_MENU, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(l);
    lv_refr_now(NULL);   /* draw + flush before the format freezes rendering */
}

static void fmt_overlay_timer_cb(lv_timer_t *t)
{
    int st = app_fs_state();
    if (st == APP_FS_FORMATTING) {
        fmt_overlay_show();
    } else if (st == APP_FS_READY || st == APP_FS_FAIL) {
        if (s_fmt_overlay) { lv_obj_del(s_fmt_overlay); s_fmt_overlay = NULL; }
        lv_timer_del(t);
        s_fmt_overlay_tmr = NULL;
    }
}
#endif /* LV_REALDEVICE */

/* Defined further down (cockpit render op); cockpit_screen_init() calls it to
 * set the static unit captions + bump the units epoch at (re)build time. */
static void cockpit_units_changed(void);

/* Per-screen chrome РІР‚вЂќ applied every time the cockpit screen is (re)built (boot,
 * and again when the user switches back to the cockpit theme). The one-time
 * bits (settings_wrapper_init, the format-notice timer, theme registration)
 * live in custom_init_once() at the bottom of this file. */
static void cockpit_screen_init(lv_ui *ui)
{
    /* Disable screen panning РІР‚вЂќ dashboard is a static layout. */
    lv_obj_clear_flag(ui->dashboard_Classic, LV_OBJ_FLAG_SCROLLABLE);

    /* Widen the touch targets of VESC / STAT / SET. This belongs here rather
     * than in cockpit_create(): Cockpit is theme 0 and therefore already
     * active at boot, so dashboard_theme_set() returns early and create()
     * never runs for it РІР‚вЂќ but every build of the screen comes through here. */
    dashboard_nav_widen_touch(ui->dashboard_Classic_status_vesc,
                              ui->dashboard_Classic_statistics_button,
                              ui->dashboard_Classic_Settings_text);

    // BLE status is shown via dashboard_status_bt text РІР‚вЂќ the
    // ble_connected_img icon has been removed from the project.
    // Setup_scr_dashboard paints "BT" in bright accent by default;
    // dim it on init since no peer is connected yet. update_ble_status()
    // will repaint when a peer joins (its internal old_state == false
    // dedup matches the inactive look we set here).
    if (ui->dashboard_Classic_status_bt) {
        lv_obj_set_style_text_color(ui->dashboard_Classic_status_bt,
                                    lv_color_hex(0x4A5358), LV_PART_MAIN);
        lv_obj_set_style_text_opa(ui->dashboard_Classic_status_bt,
                                  LV_OPA_50, LV_PART_MAIN);
    }

    // Initialize ESC not connected text as hidden (will be shown and blink if ESC disconnects)
    if (ui->dashboard_Classic_esc_not_connected_text != NULL) {
        lv_obj_add_flag(ui->dashboard_Classic_esc_not_connected_text, LV_OBJ_FLAG_HIDDEN);
    }

    /* The battery readout is the way into the pack screen: tap the number or
     * the "%" beside it to see JK-BMS SOC / Ah / cells / temps. */
    bms_screen_attach_percent(ui->dashboard_Classic_Battery_proc_text);
    bms_screen_attach_percent(ui->dashboard_Classic_battery_pct);

    /* Voltage readout: tap reveals the true pack voltage for 10 s when the
     * Settings "voltage multiplier" / "voltage offset" is masking it (see
     * dashboard_theme.c). */
    dashboard_voltage_attach_reveal(ui->dashboard_Classic_Voltage_text);

    // Initialize cruise-active widgets as hidden (shown when CC engages).
    if (ui->dashboard_Classic_cruise_control_img != NULL) {
        lv_obj_add_flag(ui->dashboard_Classic_cruise_control_img, LV_OBJ_FLAG_HIDDEN);
    }
    if (ui->dashboard_Classic_Speed_cc_text != NULL) {
        lv_obj_add_flag(ui->dashboard_Classic_Speed_cc_text, LV_OBJ_FLAG_HIDDEN);
    }

    // Initialize cruise-rpm label as hidden (will be shown when cruise-rpm is true)
    // Cockpit: Speed_meter removed РІР‚вЂќ cruise/RPM needles are no longer needed.
    // if (ui->dashboard_Classic_Speed_meter_scale_1_ndline_0 != NULL) {
    //     lv_meter_set_indicator_value(ui->dashboard_Classic_Speed_meter, ui->dashboard_Classic_Speed_meter_scale_1_ndline_0, -1);
    //     lv_meter_set_indicator_value(ui->dashboard_Classic_Speed_meter, ui->dashboard_Classic_Speed_meter_scale_2_ndline_0, -1);
    // }

    /* Demo loop is no longer auto-started. It is toggled at runtime from
     * the Settings screen via dashboard_demo_set_active() РІР‚вЂќ see the
     * "Demo mode" switch wired up in settings_ui_init(). */

    /* Paint the "X.X KW" scale label from the saved power-max setting so the
     * bar fill ratio and the printed full-scale agree at boot. settings_wrapper
     * is already initialised in custom_init_once(). */
    cockpit_refresh_power_max_label();

    /* Flip the static speed/distance unit captions to match the saved
     * km/miles setting so they're correct from the first frame (the value
     * setters convert on their own as data arrives). Call the cockpit impl
     * directly: at (re)build time the theme registry's active pointer may not
     * be us yet, so the dashboard_units_changed() dispatcher could no-op. */
    cockpit_units_changed();

    /* Sync the invisible dashboard brightness drag slider with the saved
     * value so a touch on the slider starts from the real brightness,
     * not the GUI Guider default of 50.
     *
     * Also override default styles so phantom touches from vibration on
     * the road don't paint LVGL's default-theme blue PRESSED-state
     * highlight across the entire 300Р“вЂ”480 slider area. The slider stays
     * touch-active (still drags brightness when intentionally swiped)
     * but with transparent overlay in every state. */
    if (ui->dashboard_Classic_brightness_slider) {
        lv_slider_set_value(ui->dashboard_Classic_brightness_slider,
                            settings_wrapper_get_brightness(), LV_ANIM_OFF);
        lv_obj_t *sl = ui->dashboard_Classic_brightness_slider;
        lv_obj_set_style_bg_opa(sl, 0, LV_PART_MAIN      | LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(sl, 0, LV_PART_INDICATOR | LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(sl, 0, LV_PART_KNOB      | LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(sl, 0, LV_PART_MAIN      | LV_STATE_FOCUSED);
        lv_obj_set_style_bg_opa(sl, 0, LV_PART_INDICATOR | LV_STATE_FOCUSED);
        lv_obj_set_style_bg_opa(sl, 0, LV_PART_KNOB      | LV_STATE_FOCUSED);
        lv_obj_set_style_outline_width(sl, 0, LV_PART_MAIN | LV_STATE_PRESSED);
        lv_obj_set_style_outline_width(sl, 0, LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_style_shadow_width(sl, 0, LV_PART_MAIN | LV_STATE_PRESSED);
        lv_obj_set_style_shadow_width(sl, 0, LV_PART_MAIN | LV_STATE_FOCUSED);
    }

#if defined(ENABLE_WALL_CLOCK) && !ENABLE_WALL_CLOCK
    /* Wall clock disabled at compile time (see main/config.h, mirrored
     * in components/vesc_ui/CMakeLists.txt) РІР‚вЂќ hide cur_time_label so
     * the placeholder "00:42:18" doesn't sit on the dashboard. */
    if (ui->dashboard_Classic_cur_time_label) {
        lv_obj_add_flag(ui->dashboard_Classic_cur_time_label, LV_OBJ_FLAG_HIDDEN);
    }
#endif

    /* GUI Guider's music-info tileview ships with a dark fill + light
     * border which flashes on the dashboard for the second or two
     * between setup_scr_dashboard and the first media-frame. Style
     * overrides on the various LV_PART_* don't reliably win against
     * the default theme, so we just hide the whole tileview until
     * music_info_view shows its first track. The view itself flips the
     * HIDDEN flag back off through music_info_view_set_visible(). */
    if (ui->dashboard_Classic_music_info) {
        lv_obj_add_flag(ui->dashboard_Classic_music_info, LV_OBJ_FLAG_HIDDEN);
    }
}

/* 4 Hz tick (~250 ms). sinf() drives smooth value sweeps; every change goes
 * through update_speed() and friends, the same path used on real hardware. */
static void cockpit_demo_tick(lv_timer_t * t)
{
    (void)t;
    /* Same guard as vesc_ui_updater: don't drive dashboard widgets while another
     * screen is active, or in DIRECT (partial) render mode the demo values bleed
     * through Settings/Statistics. */
    if (lv_scr_act() != guider_ui.dashboard_Classic) {
        return;
    }
    static uint32_t tick = 0;
    tick++;
    float ts = tick * 0.25f;  /* seconds */

    /* Speed: smooth sweep 0..60 km/h (full cycle ~30 s). */
    float speed = (sinf(ts * 0.21f) * 0.5f + 0.5f) * 60.0f;
    update_speed(speed);

    /* Battery: slow discharge 100..0 (full cycle ~5 min), then loops. */
    int batt = 100 - ((int)(tick / 6)) % 101;
    update_battery_proc((float)batt);

    /* Voltage swings around 52 V depending on current load. */
    float current = sinf(ts * 0.5f) * 30.0f;          /* -30..+30 A   */
    float voltage = 52.0f - current * 0.05f;           /* sag/recovery */
    update_battery_voltage(voltage);
    update_current(current);
    /* power_kW is refreshed automatically by cockpit_update_power(),
     * called from update_battery_voltage/update_current.
     * P = U * I / 1000. */

    /* Temperatures: 35..70 Р’В°C motor, 30..60 Р’В°C controller. */
    update_temp_motor(50.0f + sinf(ts * 0.13f) * 18.0f);
    update_temp_fet  (45.0f + sinf(ts * 0.17f) * 15.0f);

    /* Trip and odo grow monotonically. */
    static float trip_km = 0.0f;
    trip_km += 0.01f;
    update_trip(trip_km);
    update_odometer(4128.0f + trip_km);

    /* Amp-hours = integral of |I| over time (Ah = AР’В·h). 250 ms = 1/14400 h. */
    static float ah_consumed = 0.0f;
    ah_consumed += fabsf(current) * (0.25f / 3600.0f);
    update_amp_hours(ah_consumed);

    /* Range estimate ~ (batt% * 0.6) km. */
    update_range((float)batt * 0.6f);

    /* Uptime. */
    update_uptime(tick * 250U);

    /* Mode flips every ~30 s. */
    update_mode_text((tick / 120) % 3);

    /* BLE status is intentionally NOT touched here. vesc_ui_updater pushes
     * the real ble_host_is_connected() at 10 Hz outside the demo gate, so
     * if we toggled it from the demo the icon would flicker between the
     * fake value and the real one. The icon stays truthful in demo. */

    /* ESC link: 20 s connected, 5 s disconnected (25 s cycle). When
     * disconnected, esc_not_connected_text appears and (per existing logic)
     * starts blinking. */
    update_esc_connection_status((tick % 100) < 80);

    /* Cruise control: 15 s engaged, 15 s idle. When engaged, target speed
     * follows a slow sine around 45 km/h. */
    bool cc_on = (tick / 60) % 2;
    update_cruise_control_status(cc_on);
    if (cc_on) {
        update_cruise_speed(45.0f + sinf(ts * 0.3f) * 5.0f);
    }
}

static lv_timer_t *s_demo_timer = NULL;

bool dashboard_demo_is_active(void) {
    return s_demo_timer != NULL;
}

void dashboard_demo_set_active(bool on) {
    if (on && !s_demo_timer) {
        s_demo_timer = lv_timer_create(cockpit_demo_tick, 250, NULL);
    } else if (!on && s_demo_timer) {
        lv_timer_del(s_demo_timer);
        s_demo_timer = NULL;
    }
}

void speed_meter_timer_cb(lv_timer_t * t)
{
    
}

void home_label_digit_animation(lv_ui *ui)
{

}

void digital_cluster_chart_timer_cb(lv_timer_t * t)
{
    
}

void play_music(lv_ui *ui)
{
   
}

static const void * lv_demo_music_get_list_img(uint32_t track_id)
{
    (void)track_id;
    return NULL;
}

void music_album_next(bool next)
{
   
}

void reset_icon_pressed(void)
{
    #ifdef LV_REALDEVICE
    battery_calc_reset_trip_and_ah();
    #endif
}

static void cockpit_current(float current)
{
    static float old_value = -999.0f;
    if (current == old_value) {
        return;
    }
    old_value = current;
    
    int value = current;
    /* Cockpit: Current_meter removed, needle/arcs no longer needed. */
    // int abs_value = abs(value);
    // lv_meter_set_indicator_value(guider_ui.dashboard_Classic_Current_meter, guider_ui.dashboard_Classic_Current_meter_scale_0_ndline_0, abs_value);
    // if (value>0) {
    //     lv_meter_set_indicator_end_value(guider_ui.dashboard_Classic_Current_meter, guider_ui.dashboard_Classic_Current_meter_scale_0_arc_1, abs_value);
    //     lv_meter_set_indicator_end_value(guider_ui.dashboard_Classic_Current_meter, guider_ui.dashboard_Classic_Current_meter_scale_0_arc_2, 0);
    // } else {
    //     lv_meter_set_indicator_end_value(guider_ui.dashboard_Classic_Current_meter, guider_ui.dashboard_Classic_Current_meter_scale_0_arc_1, 0);
    //     lv_meter_set_indicator_end_value(guider_ui.dashboard_Classic_Current_meter, guider_ui.dashboard_Classic_Current_meter_scale_0_arc_2, abs_value);
    // }
    (void)value;
    char text[10];
    sprintf(text,"%.1f A", current);
    lv_label_set_text(guider_ui.dashboard_Classic_Current_text,text);

    /* Cockpit: recompute power using cached voltage. */
    s_cockpit_last_current_a = current;
    cockpit_update_power();
}

static void cockpit_speed(float speed)
{
    static float old_value = -999.0f;
    static int   old_epoch = -1;
    if (speed == old_value && old_epoch == s_units_epoch) {
        return;
    }
    old_value = speed;
    old_epoch = s_units_epoch;

    int value = speed;  /* canonical km/h РІР‚вЂќ drives the bar + atomic snapshot */

    /* Cockpit: Speed_meter removed РІР‚вЂќ needle/arc no longer needed. */
    // lv_meter_set_indicator_value(guider_ui.dashboard_Classic_Speed_meter, guider_ui.dashboard_Classic_Speed_meter_scale_0_ndline_0, value);
    // lv_meter_set_indicator_end_value(guider_ui.dashboard_Classic_Speed_meter, guider_ui.dashboard_Classic_Speed_meter_scale_0_arc_0, value);

    /* Cockpit: zero-padded 2-digit format (32, 05) and horizontal bar fill.
     * The printed digits honour the km/miles toggle; the bar + atomic
     * snapshot stay in canonical km/h (bar scale is fixed 0..60 km/h and the
     * AA HUD reader converts on its own). */
    int disp = (int)settings_wrapper_speed_to_display(speed);
    char text[10];
    int v_clamped    = value < 0 ? 0 : (value > 999 ? 999 : value);
    int disp_clamped = disp  < 0 ? 0 : (disp  > 999 ? 999 : disp);
    snprintf(text, sizeof(text), "%02d", disp_clamped);
    lv_label_set_text(guider_ui.dashboard_Classic_Speed_text, text);
    cockpit_paint_speed_bar(value, 60);
    atomic_store(&s_cockpit_speed_value, v_clamped);
}

static void cockpit_cruise_speed(float speed)
{
    if (cruise_active == 0) {
        return;
    }
    static float old_value = -999.0f;
    static int   old_epoch = -1;
    if (speed == old_value && old_epoch == s_units_epoch) {
        return;
    }
    if (speed < 0) {
        return;
    }
    old_value = speed;
    old_epoch = s_units_epoch;

    int value = (int)settings_wrapper_speed_to_display(speed);
    /* Cockpit: write cruise target speed into Speed_cc_text. The widget is
     * shown/hidden by update_cruise_control_status(); here we only update
     * the value so it is ready when CC engages. */
    if (guider_ui.dashboard_Classic_Speed_cc_text) {
        char text[8];
        snprintf(text, sizeof(text), "%d", value);
        lv_label_set_text(guider_ui.dashboard_Classic_Speed_cc_text, text);
    }
}


static void cockpit_battery_proc(float battery_proc)
{
    static float old_value = -999.0f;
    const bool na = isnan(battery_proc);
    if (na ? isnan(old_value) : battery_proc == old_value) {
        return;
    }
    old_value = battery_proc;

    /* No pack reading (BMS source selected but offline): say so. The big
     * 64 px face is too wide for the box the two digits live in, so use the
     * 32 px face and hide the "%" glyph next door. */
    if (na) {
        lv_label_set_text(guider_ui.dashboard_Classic_Battery_proc_text, "N/A");
        lv_obj_set_style_text_font(guider_ui.dashboard_Classic_Battery_proc_text,
                                   &lv_font_Antonio_Regular_32, LV_PART_MAIN);
        lv_obj_set_style_text_color(guider_ui.dashboard_Classic_Battery_proc_text,
                                    COCKPIT_MUTED, LV_PART_MAIN);
        if (guider_ui.dashboard_Classic_battery_pct) {
            lv_obj_add_flag(guider_ui.dashboard_Classic_battery_pct,
                            LV_OBJ_FLAG_HIDDEN);
        }
        cockpit_paint_battery_bar(0);
        atomic_store(&s_cockpit_battery_proc_value, -1);
        return;
    }

    lv_obj_set_style_text_font(guider_ui.dashboard_Classic_Battery_proc_text,
                               &lv_font_Antonio_Regular_64, LV_PART_MAIN);
    if (guider_ui.dashboard_Classic_battery_pct) {
        lv_obj_clear_flag(guider_ui.dashboard_Classic_battery_pct,
                          LV_OBJ_FLAG_HIDDEN);
    }

    int value = battery_proc;

    /* Cockpit: Battery_meter removed РІР‚вЂќ arc/needle no longer used. */
    // lv_meter_set_indicator_value(guider_ui.dashboard_Classic_Battery_meter, guider_ui.dashboard_Classic_Battery_meter_scale_0_ndline_0, 100-value);
    // lv_meter_set_indicator_start_value(guider_ui.dashboard_Classic_Battery_meter, guider_ui.dashboard_Classic_Battery_meter_scale_0_arc_1, 100-value);

    int v_clamped = value > 99 ? 99 : (value < 0 ? 0 : value);
    char text[10];
    snprintf(text, sizeof(text), "%d", v_clamped);
    lv_label_set_text(guider_ui.dashboard_Classic_Battery_proc_text,text);

    /* Cockpit: digit color + vertical bar fill per the 50/20 rule. */
    lv_color_t bcol = cockpit_battery_color(v_clamped);
    lv_obj_set_style_text_color(guider_ui.dashboard_Classic_Battery_proc_text, bcol, LV_PART_MAIN);
    cockpit_paint_battery_bar(v_clamped);
    atomic_store(&s_cockpit_battery_proc_value, v_clamped);
}

static void cockpit_trip(float trip_distance)
{
    static float old_value = -999.0f;
    static int   old_epoch = -1;
    if (trip_distance == old_value && old_epoch == s_units_epoch) {
        return;
    }
    old_value = trip_distance;
    old_epoch = s_units_epoch;

    char text[10];
    sprintf(text,"%0.1f", settings_wrapper_dist_to_display(trip_distance));
    lv_label_set_text(guider_ui.dashboard_Classic_TRIP_text,text);
}

static void cockpit_range(float range_distance)
{
    static float old_value = -999.0f;
    static int   old_epoch = -1;
    const bool   na = !isfinite(range_distance);
    /* NaN never compares equal to itself, so the cache has to treat "N/A" as
     * one value of its own or it repaints the label on every tick. */
    if ((!na && range_distance == old_value && old_epoch == s_units_epoch) ||
        (na && isnan(old_value) && old_epoch == s_units_epoch)) {
        return;
    }
    old_value = range_distance;
    old_epoch = s_units_epoch;

    char text[10];
    if (na) snprintf(text, sizeof(text), "N/A");
    else    snprintf(text, sizeof(text), "%.1f",
                     settings_wrapper_dist_to_display(range_distance));
    lv_label_set_text(guider_ui.dashboard_Classic_Range_text, text);
}

/* Dual-head temperatures. When a second VESC head is configured AND its passive
 * CAN STATUS is fresh, each temperature reads "h1/h2" (e.g. "34/37"). The string
 * widens, so dual mode grows the value labels leftward (right edge fixed) and
 * nudges the Р’В°C units right to make room; single-head layout is the GUI-Guider
 * default. vesc_head2_get_temps() is device-only РІР‚вЂќ the simulator stays single. */
static bool dashboard_head2_temps(float *fet, float *motor)
{
    return settings_wrapper_head2_temps(fet, motor);
}

static void dashboard_temps_apply_layout(bool dual)
{
    lv_obj_t *mot = guider_ui.dashboard_Classic_temp_mot_text;
    lv_obj_t *esc = guider_ui.dashboard_Classic_temp_esc_text;
    lv_obj_t *mu  = guider_ui.dashboard_Classic_col_mtmp_unit;
    lv_obj_t *cu  = guider_ui.dashboard_Classic_col_ctmp_unit;
    if (!mot || !esc || !mu || !cu) return;

    /* Two heads show "34/37" where one shows "34", so the value box has to hold
     * roughly twice the digits. The 800-wide row has 60 px to spare left of
     * each temperature, so the box grows leftwards РІР‚вЂќ its right edge, where the
     * degree sign sits, stays put РІР‚вЂќ and the unit slides 6 px clear.
     *
     * The 480 panel has no such room: its bottom row is five columns of 84..108
     * px with a divider immediately left of each value. There the value steps
     * down a size instead, where the worst case "999/999" measures 68 px and
     * fits the 70 px box (it is 96 px at the full size). */
    const lv_coord_t grow       = UI_NARROW ? 0 : 60;
    const lv_coord_t unit_shift = UI_NARROW ? 0 : 6;

    /* Single-head geometry is whatever GUI Guider laid out for THIS panel, read
     * back off the widgets instead of written here as numbers: the 800x480 and
     * 480x480 projects place this row differently, and the literals that used to
     * live here (479 / 637 / 582 / 742) pushed the 480 build's temperatures off
     * the right edge of the screen РІР‚вЂќ the cells came up empty.
     *
     * The base is re-read whenever these are not the widgets it was taken from:
     * the dashboard screen can be torn down and rebuilt, which resets them to
     * the GUI Guider coordinates, and a static "already applied" flag alone
     * would desync from that. The pointer compare catches a rebuild that lands
     * elsewhere in the heap, the geometry compare one that reuses the address. */
    static lv_obj_t *base_of;
    static lv_coord_t b_mot_x, b_mot_y, b_mot_w, b_mot_h;
    static lv_coord_t b_esc_x, b_esc_y, b_esc_w, b_esc_h;
    static lv_coord_t b_mu_x, b_mu_y, b_cu_x, b_cu_y;
    static const lv_font_t *b_font;
    static bool dual_applied;

    bool stale = (base_of != mot);
    if (!stale) {
        stale = (lv_obj_get_x(mot) != (dual_applied ? b_mot_x - grow : b_mot_x));
    }
    if (stale) {
        lv_obj_update_layout(mot);
        b_mot_x = lv_obj_get_x(mot);     b_mot_y = lv_obj_get_y(mot);
        b_mot_w = lv_obj_get_width(mot); b_mot_h = lv_obj_get_height(mot);
        b_esc_x = lv_obj_get_x(esc);     b_esc_y = lv_obj_get_y(esc);
        b_esc_w = lv_obj_get_width(esc); b_esc_h = lv_obj_get_height(esc);
        b_mu_x  = lv_obj_get_x(mu);      b_mu_y  = lv_obj_get_y(mu);
        b_cu_x  = lv_obj_get_x(cu);      b_cu_y  = lv_obj_get_y(cu);
        b_font  = lv_obj_get_style_text_font(mot, LV_PART_MAIN);
        base_of = mot;
        dual_applied = false;
    }
    else if (dual == dual_applied) {
        return;
    }

    if (dual) {
        lv_obj_set_pos (mot, b_mot_x - grow, b_mot_y);
        lv_obj_set_size(mot, b_mot_w + grow, b_mot_h);
        lv_obj_set_pos (mu,  b_mu_x + unit_shift, b_mu_y);
        lv_obj_set_pos (esc, b_esc_x - grow, b_esc_y);
        lv_obj_set_size(esc, b_esc_w + grow, b_esc_h);
        lv_obj_set_pos (cu,  b_cu_x + unit_shift, b_cu_y);
        if (UI_NARROW) {
            lv_obj_set_style_text_font(mot, &lv_font_Antonio_Regular_22, 0);
            lv_obj_set_style_text_font(esc, &lv_font_Antonio_Regular_22, 0);
        }
    } else {
        lv_obj_set_pos (mot, b_mot_x, b_mot_y);
        lv_obj_set_size(mot, b_mot_w, b_mot_h);
        lv_obj_set_pos (mu,  b_mu_x, b_mu_y);
        lv_obj_set_pos (esc, b_esc_x, b_esc_y);
        lv_obj_set_size(esc, b_esc_w, b_esc_h);
        lv_obj_set_pos (cu,  b_cu_x, b_cu_y);
        if (UI_NARROW && b_font) {
            lv_obj_set_style_text_font(mot, b_font, 0);
            lv_obj_set_style_text_font(esc, b_font, 0);
        }
    }
    dual_applied = dual;
}

static void cockpit_temp_fet(float temp_fet)
{
    static int old_v1 = -9999, old_v2 = -9999, old_dual = -1, old_epoch = -1;

    float fet2 = 0.0f, mot2 = 0.0f;
    bool  dual = dashboard_head2_temps(&fet2, &mot2);
    dashboard_temps_apply_layout(dual);

    int v1 = (int)settings_wrapper_temp_to_display(temp_fet);
    int v2 = dual ? (int)settings_wrapper_temp_to_display(fet2) : 0;
    if (v1 == old_v1 && v2 == old_v2 &&
        old_dual == (dual ? 1 : 0) && old_epoch == s_units_epoch) {
        return;
    }
    old_v1 = v1; old_v2 = v2; old_dual = dual ? 1 : 0; old_epoch = s_units_epoch;

    char text[16];
    if (dual) sprintf(text, "%d/%d", v1, v2);
    else      sprintf(text, "%d", v1);
    lv_label_set_text(guider_ui.dashboard_Classic_temp_esc_text, text);
}

static void cockpit_temp_motor(float temp_motor)
{
    static int old_v1 = -9999, old_v2 = -9999, old_dual = -1, old_epoch = -1;

    float fet2 = 0.0f, mot2 = 0.0f;
    bool  dual = dashboard_head2_temps(&fet2, &mot2);
    dashboard_temps_apply_layout(dual);

    int v1 = (int)settings_wrapper_temp_to_display(temp_motor);
    int v2 = dual ? (int)settings_wrapper_temp_to_display(mot2) : 0;
    if (v1 == old_v1 && v2 == old_v2 &&
        old_dual == (dual ? 1 : 0) && old_epoch == s_units_epoch) {
        return;
    }
    old_v1 = v1; old_v2 = v2; old_dual = dual ? 1 : 0; old_epoch = s_units_epoch;

    char text[16];
    if (dual) sprintf(text, "%d/%d", v1, v2);
    else      sprintf(text, "%d", v1);
    lv_label_set_text(guider_ui.dashboard_Classic_temp_mot_text, text);
}

static void cockpit_amp_hours(float amp_hours)
{
    static float old_value = -999.0f;
    const bool na = isnan(amp_hours);
    if (na ? isnan(old_value) : amp_hours == old_value) {
        return;
    }
    old_value = amp_hours;

    char text[16];
    if (na) snprintf(text, sizeof(text), "N/A Ah");
    else    snprintf(text, sizeof(text), "%.1f Ah", amp_hours);
    lv_label_set_text(guider_ui.dashboard_Classic_Ah_text, text);
}

static void cockpit_battery_temp(float battery_temp)
{
    static float old_value = -999.0f;
    if (battery_temp == old_value) {
        return;
    }
    old_value = battery_temp;
    
    int value = battery_temp;
    /* Cockpit: temp_bat_text removed РІР‚вЂќ battery temperature is not displayed. */
    (void)value;
    // char text[10];
    // sprintf(text,"%d", value);
    // lv_label_set_text(guider_ui.dashboard_Classic_temp_bat_text, text);
}

static void cockpit_battery_voltage(float battery_voltage)
{
    static float old_value = -999.0f;
    if (battery_voltage == old_value) {
        return;
    }
    old_value = battery_voltage;
    
    char text[10];
    sprintf(text,"%.1f", battery_voltage);

    lv_label_set_text(guider_ui.dashboard_Classic_Voltage_text,text);

    /* Cockpit: recompute power using cached current. */
    s_cockpit_last_voltage_v = battery_voltage;
    cockpit_update_power();
}


static void cockpit_odometer(float odometer)
{
    static float old_value = -999.0f;
    static int   old_epoch = -1;
    if (odometer == old_value && old_epoch == s_units_epoch) {
        return;
    }
    old_value = odometer;
    old_epoch = s_units_epoch;

    int value = (int)settings_wrapper_dist_to_display(odometer);
    char text[10];
    sprintf(text,"%05d", value);

    lv_label_set_text(guider_ui.dashboard_Classic_odo_text,text);
}

static void cockpit_units_changed(void)
{
    /* Force the value setters to re-format on their next push even though the
     * canonical km/km-h numbers haven't changed. */
    s_units_epoch++;

    /* Static unit captions are GUI-Guider-generated; we only retext them at
     * runtime so a regen of setup_scr_dashboard.c never has to be touched.
     * AVG column is hidden, Range shows a bare number after first update РІР‚вЂќ
     * neither needs a caption flip. */
    bool imperial = settings_wrapper_get_use_imperial();
    if (guider_ui.dashboard_Classic_speed_label)
        lv_label_set_text(guider_ui.dashboard_Classic_speed_label,
                          imperial ? "SPEED · MPH" : "SPEED · KM/H");
    if (guider_ui.dashboard_Classic_col_trip_unit)
        lv_label_set_text(guider_ui.dashboard_Classic_col_trip_unit, settings_wrapper_dist_unit());
    if (guider_ui.dashboard_Classic_col_odo_unit)
        lv_label_set_text(guider_ui.dashboard_Classic_col_odo_unit, settings_wrapper_dist_unit());
    /* Temperature captions (motor / controller). */
    if (guider_ui.dashboard_Classic_col_mtmp_unit)
        lv_label_set_text(guider_ui.dashboard_Classic_col_mtmp_unit, settings_wrapper_temp_unit());
    if (guider_ui.dashboard_Classic_col_ctmp_unit)
        lv_label_set_text(guider_ui.dashboard_Classic_col_ctmp_unit, settings_wrapper_temp_unit());
}

static void cockpit_fps(int fps)
{
    /* Cockpit: fps_text removed РІР‚вЂќ FPS counter is not displayed anymore. */
    (void)fps;
}

static void cockpit_uptime(uint32_t uptime)
{
    int value = uptime/1000;
    static uint32_t old_value = -999;
    if (value == old_value) {
        return;
    }
    old_value = value;
    
    char text[20];
    sprintf(text,"%02d:%02d:%02d", value/3600, (value%3600)/60, value%60);
    lv_label_set_text(guider_ui.dashboard_Classic_uptime_text,text);
}

static void cockpit_cur_time(int hour, int minute, int second)
{
    if (!guider_ui.dashboard_Classic_cur_time_label) return;
    static int old_h = -1, old_m = -1, old_s = -1;
    if (hour == old_h && minute == old_m && second == old_s) return;
    old_h = hour; old_m = minute; old_s = second;
    char text[12];
    snprintf(text, sizeof(text), "%02d:%02d:%02d", hour, minute, second);
    lv_label_set_text(guider_ui.dashboard_Classic_cur_time_label, text);
}

/* Phone-pushed clock (no on-device RTC): show "HH:MM" and reveal the
 * label, which boots hidden when the wall clock is compiled out. The
 * caller (vesc_ui_updater) polls notif_bridge and hides the label again
 * via hide_cur_time() once the phone stops sending updates. */
static void cockpit_cur_time_hm(int hour, int minute)
{
    lv_obj_t *lbl = guider_ui.dashboard_Classic_cur_time_label;
    if (!lbl) return;
    static int old_h = -1, old_m = -1;
    if (hour != old_h || minute != old_m) {
        old_h = hour; old_m = minute;
        char text[8];
        snprintf(text, sizeof(text), "%02d:%02d", hour, minute);
        lv_label_set_text(lbl, text);
    }
    if (lv_obj_has_flag(lbl, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_clear_flag(lbl, LV_OBJ_FLAG_HIDDEN);
    }
}

static void cockpit_hide_cur_time(void)
{
    lv_obj_t *lbl = guider_ui.dashboard_Classic_cur_time_label;
    if (lbl && !lv_obj_has_flag(lbl, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(lbl, LV_OBJ_FLAG_HIDDEN);
    }
}

static void cockpit_hide_mode_text(void)
{
    lv_obj_t *lbl = guider_ui.dashboard_Classic_mode_text;
    if (lbl && !lv_obj_has_flag(lbl, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(lbl, LV_OBJ_FLAG_HIDDEN);
    }
}

static void cockpit_mode_text(uint8_t mode)
{
    /* Re-show in case it was hidden while Lisp data was absent (no script). */
    lv_obj_t *lbl = guider_ui.dashboard_Classic_mode_text;
    if (lbl && lv_obj_has_flag(lbl, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_clear_flag(lbl, LV_OBJ_FLAG_HIDDEN);
    }

    static uint8_t old_mode = -1;
    if (mode == old_mode) {
        return;
    }
    old_mode = mode;

    char text[20];
    sprintf(text,"MODE %d", mode+1);
    lv_label_set_text(guider_ui.dashboard_Classic_mode_text,text);
}

static void cockpit_ble_status(bool connected)
{
    static bool old_state = false;
    if (connected == old_state) {
        return;
    }
    old_state = connected;
    
    /* Cockpit: status bar "BT" text РІР‚вЂќ accent when connected, dim when not. */
    if (guider_ui.dashboard_Classic_status_bt) {
        lv_obj_set_style_text_color(
            guider_ui.dashboard_Classic_status_bt,
            connected ? COCKPIT_ACCENT : lv_color_hex(0x4A5358) /* TEXT_FAINT */,
            LV_PART_MAIN);
        lv_obj_set_style_text_opa(
            guider_ui.dashboard_Classic_status_bt,
            connected ? LV_OPA_COVER : LV_OPA_50,
            LV_PART_MAIN);
    }
}

static void cockpit_cruise_control_status(bool active)
{
    static bool old_state = false;
    if (active == old_state) {
        return;
    }
    old_state = active;
    
    // Show/hide cruise icon and target-speed text together.
    if (active) {
        if (guider_ui.dashboard_Classic_cruise_control_img)
            lv_obj_clear_flag(guider_ui.dashboard_Classic_cruise_control_img, LV_OBJ_FLAG_HIDDEN);
        if (guider_ui.dashboard_Classic_Speed_cc_text)
            lv_obj_clear_flag(guider_ui.dashboard_Classic_Speed_cc_text, LV_OBJ_FLAG_HIDDEN);
        cruise_active = 1;
    } else {
        if (guider_ui.dashboard_Classic_cruise_control_img)
            lv_obj_add_flag(guider_ui.dashboard_Classic_cruise_control_img, LV_OBJ_FLAG_HIDDEN);
        if (guider_ui.dashboard_Classic_Speed_cc_text)
            lv_obj_add_flag(guider_ui.dashboard_Classic_Speed_cc_text, LV_OBJ_FLAG_HIDDEN);
        cruise_active = 0;
    }
}

static void cockpit_esc_connection_status(bool connected)
{
    static bool old_state = true;
    static uint32_t last_blink_time = 0;
    static bool blink_state = false;
    
    // Handle connection state change
    if (connected != old_state) {
        old_state = connected;
        if (connected) {
            // ESC connected - hide warning text
            lv_obj_add_flag(guider_ui.dashboard_Classic_esc_not_connected_text, LV_OBJ_FLAG_HIDDEN);
            //lv_obj_clear_flag(guider_ui.dashboard_Classic_Ah_const_text, LV_OBJ_FLAG_HIDDEN);
            //lv_obj_clear_flag(guider_ui.dashboard_Classic_Ah_text, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(guider_ui.dashboard_Classic_mode_text, LV_OBJ_FLAG_HIDDEN);
            /* Re-show the STATISTICS entry point on reconnect РІР‚вЂќ the blink loop
             * (which only runs while disconnected) may have left it hidden. */
            lv_obj_clear_flag(guider_ui.dashboard_Classic_statistics_button, LV_OBJ_FLAG_HIDDEN);
        } else {
            // ESC disconnected - show warning text (will start blinking)
            lv_obj_clear_flag(guider_ui.dashboard_Classic_esc_not_connected_text, LV_OBJ_FLAG_HIDDEN);
            //lv_obj_add_flag(guider_ui.dashboard_Classic_Ah_text, LV_OBJ_FLAG_HIDDEN);
            //lv_obj_add_flag(guider_ui.dashboard_Classic_Ah_const_text, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(guider_ui.dashboard_Classic_mode_text, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(guider_ui.dashboard_Classic_statistics_button, LV_OBJ_FLAG_HIDDEN);
            blink_state = true;
        }
    }
    
    // Blink warning text if ESC is not connected
    if (!connected) {
        uint32_t now = lv_tick_get();
        
        // Toggle visibility every 500ms
        if (now - last_blink_time >= 500) {
            last_blink_time = now;
            blink_state = !blink_state;
            
            if (blink_state) {
                //lv_obj_add_flag(guider_ui.dashboard_Classic_Ah_text, LV_OBJ_FLAG_HIDDEN);
                //lv_obj_add_flag(guider_ui.dashboard_Classic_Ah_const_text, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(guider_ui.dashboard_Classic_esc_not_connected_text, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(guider_ui.dashboard_Classic_statistics_button, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(guider_ui.dashboard_Classic_esc_not_connected_text, LV_OBJ_FLAG_HIDDEN);
                //lv_obj_clear_flag(guider_ui.dashboard_Classic_Ah_const_text, LV_OBJ_FLAG_HIDDEN);
                //lv_obj_clear_flag(guider_ui.dashboard_Classic_Ah_text, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(guider_ui.dashboard_Classic_statistics_button, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
}

static void cockpit_navigation_icon(const uint8_t *img_data, uint32_t data_size, uint16_t width, uint16_t height, lv_img_cf_t color_format)
{
    /* Cockpit: navigation_icon removed РІР‚вЂќ there is nowhere to render the
     * navigation icon, so buffer allocations would be pointless. */
    (void)img_data; (void)data_size; (void)width; (void)height; (void)color_format;
}

static void cockpit_navigation_text(const char *text)
{
    /* Cockpit: navigation_text removed from the project. */
    (void)text;
}

static void cockpit_music_text(const char *text)
{
    /* Cockpit: music_text removed from the project. */
    (void)text;
}

/* The dashboard's invisible full-screen brightness drag slider. HIDDEN also
 * takes it out of LVGL's hit-testing, so hiding is what disables the gesture РІР‚вЂќ
 * the slider is already invisible (styled bg_opa 0 in cockpit_screen_init). */
static void cockpit_brightness_gesture(bool enabled)
{
    lv_obj_t *sl = guider_ui.dashboard_Classic_brightness_slider;
    if (!sl) return;
    if (enabled) lv_obj_clear_flag(sl, LV_OBJ_FLAG_HIDDEN);
    else         lv_obj_add_flag(sl, LV_OBJ_FLAG_HIDDEN);
}

// ============================================================================
// SETTINGS UI IMPLEMENTATION
// ============================================================================

// Debounced NVS commit. Each spinbox tick / slider drag step during a rapid
// burst would otherwise issue an nvs_commit on the LVGL thread (~100ms of
// flash write) and starve touch_input's lock attempt, producing
// "esp_lv_adapter_lock: Failed to acquire LVGL lock" and a visible freeze.
// We update the in-memory cache live via the *_volatile setters (so the
// UI/hot-apply react immediately) and only commit to NVS once the user
// stops adjusting (debounce period below).
#define DEBOUNCED_COMMIT_PERIOD_MS 800

typedef struct {
    lv_timer_t *timer;
    void (*persist)(void);
} debounced_commit_t;

static void debounced_commit_timer_cb(lv_timer_t *t) {
    debounced_commit_t *d = (debounced_commit_t *)t->user_data;
    if (d && d->persist) d->persist();
    lv_timer_del(t);
    if (d) d->timer = NULL;
}

static void debounced_commit_schedule(debounced_commit_t *d,
                                      void (*persist)(void)) {
    d->persist = persist;
    if (d->timer) {
        lv_timer_reset(d->timer);
    } else {
        d->timer = lv_timer_create(debounced_commit_timer_cb,
                                   DEBOUNCED_COMMIT_PERIOD_MS, d);
        lv_timer_set_repeat_count(d->timer, 1);
    }
}

static debounced_commit_t s_brightness_commit;
/* Separate from s_brightness_commit on purpose: debounced_commit_schedule()
 * overwrites the pending persist fn, so sharing one slot between the
 * brightness VALUE and the gesture FLAG would drop whichever write was armed
 * first. */
static debounced_commit_t s_brightness_gesture_commit;
static debounced_commit_t s_music_widget_commit;
static debounced_commit_t s_music_buttons_commit;
static debounced_commit_t s_battery_capacity_commit;
static debounced_commit_t s_power_max_commit;
static debounced_commit_t s_voltage_offset_commit;
static debounced_commit_t s_voltage_multiplier_commit;
static debounced_commit_t s_theme_commit;

/* Dashboard theme dropdown. Live-switches the dashboard (no restart) and
 * debounces the NVS write РІР‚вЂќ same volatile-cache + deferred-persist pattern as
 * the other settings so the flash commit never stalls the LVGL task. The
 * dropdown index maps 1:1 to the theme registry order. */
static void theme_dropdown_event_cb(lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
    uint16_t sel = lv_dropdown_get_selected(lv_event_get_target(e));
    /* Runs on the LVGL thread (input handling) РІР‚вЂќ safe to rebuild screens. The
     * Settings screen is up, so dashboard_theme_set rebuilds the dashboard
     * offscreen; it shows when the user taps "exit". */
    dashboard_theme_set((int)sel);
    settings_wrapper_set_dashboard_theme_volatile((uint8_t)sel);
    debounced_commit_schedule(&s_theme_commit, settings_wrapper_persist_dashboard_theme);
}

/* Boot-splash repeats dropdown. Index РІвЂ вЂ™ repeat count; 0 = off. Applies on the
 * next boot (read by main/splash_screen.c at startup). */
static const uint8_t s_splash_loop_opts[] = {0, 1, 2, 3, 5};
#define SPLASH_LOOP_OPT_COUNT (sizeof(s_splash_loop_opts) / sizeof(s_splash_loop_opts[0]))

static uint16_t splash_loops_to_index(uint8_t loops) {
    for (uint16_t i = 0; i < SPLASH_LOOP_OPT_COUNT; i++) {
        if (s_splash_loop_opts[i] == loops) return i;
    }
    return 1;   /* default: "1" */
}

static void splash_loops_dropdown_event_cb(lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
    uint16_t sel = lv_dropdown_get_selected(lv_event_get_target(e));
    if (sel >= SPLASH_LOOP_OPT_COUNT) sel = 1;
    settings_wrapper_set_splash_loops(s_splash_loop_opts[sel]);
}

/* Which full-screen source the 3-finger gesture brings up from the dashboard:
 * Android Auto (the phone projecting over Wi-Fi) or the Navigator picture the
 * companion app streams over BLE. Only one of them can own the panel. Read by
 * ui_mode_toggle, so the choice applies on the next gesture. */
#if UI_HAS_ANDROID_AUTO
static void phone_screen_dropdown_event_cb(lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
    uint16_t sel = lv_dropdown_get_selected(lv_event_get_target(e));
    settings_wrapper_set_phone_screen(sel > 1 ? 0 : (uint8_t)sel);
    if (settings_info_label) {
        lv_label_set_text(settings_info_label,
                          sel == 1 ? "3-finger hold shows the Navigator"
                                   : "3-finger hold shows Android Auto");
    }
}
#endif /* UI_HAS_ANDROID_AUTO */

// Event handler for the display-flip switch. ON = 180Р’В° flip for upside-down
// mounting. The LVGL adapter's rotation is fixed at boot, so the new
// orientation only takes effect after a reboot РІР‚вЂќ tell the user.
static void display_flip_switch_event_cb(lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
    bool checked = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    settings_wrapper_set_display_flip(checked);
    if (settings_info_label) {
        lv_label_set_text(settings_info_label, "Flip: reboot to apply");
    }
}

/* Public entry from the dashboard's invisible full-screen brightness drag
 * slider (events_init_dashboard). Shares the s_brightness_commit debounce
 * timer with the settings-page slider so a fast drag doesn't queue two
 * NVS commits. Volatile setter fires the brightness callback right away,
 * the backlight tracks the drag live. */
void dashboard_brightness_slider_changed(int32_t value) {
    if (value < 0)   value = 0;
    if (value > 100) value = 100;
    settings_wrapper_set_brightness_volatile((uint8_t)value);
    debounced_commit_schedule(&s_brightness_commit,
                              settings_wrapper_persist_brightness);
}

// Event handler for brightness slider
static void brightness_slider_event_cb(lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
    lv_obj_t *slider = lv_event_get_target(e);
    int32_t value = lv_slider_get_value(slider);

    char buf[32];
    sprintf(buf, "Brightness: %d%%", (int)value);
    lv_label_set_text(settings_brightness_label, buf);

    /* Volatile setter fires the brightness callback immediately so the
     * backlight tracks the drag live; NVS commit is debounced. */
    settings_wrapper_set_brightness_volatile((uint8_t)value);
    debounced_commit_schedule(&s_brightness_commit,
                              settings_wrapper_persist_brightness);
}

// Battery Capacity РІР‚вЂќ stored as int with 0.1 Ah step (e.g., 150 РІвЂ вЂ™ 15.0 Ah)
static void battery_capacity_on_change(num_field_t *f) {
    settings_wrapper_set_battery_capacity_volatile((float)f->value / 10.0f);
    debounced_commit_schedule(&s_battery_capacity_commit,
                              settings_wrapper_persist_battery_capacity);
    if (settings_info_label) {
        lv_label_set_text(settings_info_label,
                          "Battery capacity changed - will recalibrate!");
    }
}

static void battery_capacity_plus_btn_event_cb(lv_event_t *e) {
    for (int n = step_btn_steps(e); n > 0; n--) num_field_inc(&s_battery_capacity_field);
}

static void battery_capacity_minus_btn_event_cb(lv_event_t *e) {
    for (int n = step_btn_steps(e); n > 0; n--) num_field_dec(&s_battery_capacity_field);
}

// Event handler for Battery Calculation Mode dropdown
static void battery_calc_mode_dropdown_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        lv_obj_t *dropdown = lv_event_get_target(e);
        uint16_t selected = lv_dropdown_get_selected(dropdown);
        
        /* The Bike tab already shows the selected battery source. */
        settings_wrapper_set_battery_calc_mode((uint8_t)selected);
    }
}

// Power Max РІР‚вЂќ stored as int with 0.1 kW step (e.g. 45 РІвЂ вЂ™ 4.5 kW)
static void power_max_on_change(num_field_t *f) {
    settings_wrapper_set_power_max_kw_volatile((float)f->value / 10.0f);
    cockpit_refresh_power_max_label();
    debounced_commit_schedule(&s_power_max_commit,
                              settings_wrapper_persist_power_max_kw);
    if (settings_info_label) {
        lv_label_set_text(settings_info_label, "Power scale max updated");
    }
}

static void power_max_plus_btn_event_cb(lv_event_t *e) {
    for (int n = step_btn_steps(e); n > 0; n--) num_field_inc(&s_power_max_field);
}

static void power_max_minus_btn_event_cb(lv_event_t *e) {
    for (int n = step_btn_steps(e); n > 0; n--) num_field_dec(&s_power_max_field);
}

/* Voltage offset РІР‚вЂќ stored as int tenths of a volt (e.g. 200 РІвЂ вЂ™ 20.0 V). Volts
 * subtracted from the pack voltage on the dashboard; 0 turns the feature off.
 * Same volatile + debounced-persist pattern as the other steppers. */
static void voltage_offset_on_change(num_field_t *f) {
    settings_wrapper_set_voltage_offset_volatile((float)f->value / 10.0f);
    debounced_commit_schedule(&s_voltage_offset_commit,
                              settings_wrapper_persist_voltage_offset);
    if (settings_info_label) {
        bool masked = f->value != 0 ||
                      fabsf(settings_wrapper_get_voltage_multiplier() - 1.0f) > 0.0001f;
        lv_label_set_text(settings_info_label,
                          masked
                              ? "Voltage display scaled - tap voltage on dashboard to reveal"
                              : "Voltage display unmasked - showing the real pack voltage");
    }
}

static void voltage_offset_plus_btn_event_cb(lv_event_t *e) {
    for (int n = step_btn_steps(e); n > 0; n--) num_field_inc(&s_voltage_offset_field);
}

static void voltage_offset_minus_btn_event_cb(lv_event_t *e) {
    for (int n = step_btn_steps(e); n > 0; n--) num_field_dec(&s_voltage_offset_field);
}

/* Voltage multiplier РІР‚вЂќ stored as int hundredths (e.g. 100 РІвЂ вЂ™ 1.00, 85 РІвЂ вЂ™ 0.85).
 * The dashboard shows real_voltage * multiplier - offset; 1.00 is neutral. */
static void voltage_multiplier_on_change(num_field_t *f) {
    settings_wrapper_set_voltage_multiplier_volatile((float)f->value / 100.0f);
    debounced_commit_schedule(&s_voltage_multiplier_commit,
                              settings_wrapper_persist_voltage_multiplier);
    if (settings_info_label) {
        bool masked = f->value != 100 ||
                      settings_wrapper_get_voltage_offset() > 0.0f;
        lv_label_set_text(settings_info_label,
                          masked
                              ? "Voltage display scaled - tap voltage on dashboard to reveal"
                              : "Voltage display unmasked - showing the real pack voltage");
    }
}

static void voltage_multiplier_plus_btn_event_cb(lv_event_t *e) {
    for (int n = step_btn_steps(e); n > 0; n--) num_field_inc(&s_voltage_multiplier_field);
}

static void voltage_multiplier_minus_btn_event_cb(lv_event_t *e) {
    for (int n = step_btn_steps(e); n > 0; n--) num_field_dec(&s_voltage_multiplier_field);
}

static void clock_apply_from_fields(void) {
    uint32_t cur_secs_of_day = settings_wrapper_get_clock_secs_of_day();
    int      cur_s = (int)(cur_secs_of_day % 60u);
    uint32_t new_secs_of_day =
        (uint32_t)s_clock_hour_field.value * 3600u +
        (uint32_t)s_clock_min_field.value  * 60u   +
        (uint32_t)cur_s;
    settings_wrapper_set_clock_secs_of_day(new_secs_of_day);
}

static void clock_hour_on_change(num_field_t *f) {
    (void)f;
    clock_apply_from_fields();
}

static void clock_min_on_change(num_field_t *f) {
    (void)f;
    clock_apply_from_fields();
}

static void clock_h_plus_btn_event_cb(lv_event_t *e) {
    if (step_btn_steps(e) <= 0) return;  /* repeat while held; no accel РІР‚вЂќ wrap fields want precision */
    int v = s_clock_hour_field.value + 1;
    if (v > 23) v = 0;       /* wrap 23РІвЂ вЂ™00 */
    num_field_set(&s_clock_hour_field, v);
}

static void clock_h_minus_btn_event_cb(lv_event_t *e) {
    if (step_btn_steps(e) <= 0) return;  /* repeat while held; no accel РІР‚вЂќ wrap fields want precision */
    int v = s_clock_hour_field.value - 1;
    if (v < 0) v = 23;       /* wrap 00РІвЂ вЂ™23 */
    num_field_set(&s_clock_hour_field, v);
}

static void clock_m_plus_btn_event_cb(lv_event_t *e) {
    if (step_btn_steps(e) <= 0) return;  /* repeat while held; no accel РІР‚вЂќ wrap fields want precision */
    int v = s_clock_min_field.value + 1;
    if (v > 59) v = 0;
    num_field_set(&s_clock_min_field, v);
}

static void clock_m_minus_btn_event_cb(lv_event_t *e) {
    if (step_btn_steps(e) <= 0) return;  /* repeat while held; no accel РІР‚вЂќ wrap fields want precision */
    int v = s_clock_min_field.value - 1;
    if (v < 0) v = 59;
    num_field_set(&s_clock_min_field, v);
}

// Timer callback for checking limits response
static void limits_response_timer_cb(lv_timer_t* timer) {
#ifdef LV_REALDEVICE
    static int timeout_count = 0;
    
    if (vesc_limits_is_valid()) {
        // Data received, update UI
        const vesc_motor_limits_t* limits = vesc_limits_get();
        
        // Update spinboxes with received values
        lv_spinbox_set_value(settings_motor_current_spinbox, (int32_t)(limits->l_current_max * 10));
        lv_spinbox_set_value(settings_battery_current_spinbox, (int32_t)(limits->l_in_current_max * 10));
        lv_spinbox_set_value(settings_erpm_max_spinbox, (int32_t)(limits->l_erpm_max / 1000));
        
        // Update status
        char buf[128];
        sprintf(buf, "РІСљвЂ¦ Limits loaded: Mot %.1fA, Bat %.1fA, ERPM %dk",
                limits->l_current_max, limits->l_in_current_max, (int)(limits->l_erpm_max / 1000));
        lv_label_set_text(settings_limits_status_label, buf);
        
        // Delete timer
        lv_timer_del(timer);
        timeout_count = 0;
    } else {
        // Check timeout (5 seconds)
        timeout_count++;
        if (timeout_count >= 50) { // 50 * 100ms = 5 seconds
            lv_label_set_text(settings_limits_status_label, "РІСњРЉ Timeout: No response from VESC");
            lv_timer_del(timer);
            timeout_count = 0;
        }
    }
#else
    // Simulator mode - show placeholder values
    lv_spinbox_set_value(settings_motor_current_spinbox, 600);  // 60.0A
    lv_spinbox_set_value(settings_battery_current_spinbox, 450); // 45.0A
    lv_spinbox_set_value(settings_erpm_max_spinbox, 60);         // 60k ERPM
    lv_label_set_text(settings_limits_status_label, "РІСљвЂ¦ Simulator: Placeholder values loaded");
    lv_timer_del(timer);
#endif
}

// Event handlers for VESC Limits buttons
static void read_limits_btn_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
#ifdef LV_REALDEVICE
        // Real device - communicate with VESC
        uint8_t target_vesc_id = settings_wrapper_get_target_vesc_id();
        
        // Update status label
        lv_label_set_text(settings_limits_status_label, "Reading limits from VESC...");
        
        // Request limits from VESC
        if (vesc_limits_request(target_vesc_id)) {
            // Request sent successfully, wait for response
            lv_label_set_text(settings_limits_status_label, "Request sent, waiting for response...");
            
            // Start a timer to check for response
            lv_timer_create(limits_response_timer_cb, 100, NULL);
            
        } else {
            // Request failed
            lv_label_set_text(settings_limits_status_label, "РІСњРЉ Failed to send request to VESC");
        }
#else
        // Simulator mode - load placeholder values immediately
        lv_label_set_text(settings_limits_status_label, "Simulator: Loading placeholder values...");
        
        // Start a timer to simulate loading delay
        lv_timer_create(limits_response_timer_cb, 100, NULL);
#endif
    }
}

static void apply_limits_btn_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        // Get values from spinboxes
        int32_t motor_current_raw = lv_spinbox_get_value(settings_motor_current_spinbox);
        int32_t battery_current_raw = lv_spinbox_get_value(settings_battery_current_spinbox);
        int32_t erpm_max_raw = lv_spinbox_get_value(settings_erpm_max_spinbox);
        
        // Convert to actual values
        float motor_current = motor_current_raw / 10.0f;  // Convert from 0.1A units
        float battery_current = battery_current_raw / 10.0f;  // Convert from 0.1A units
        float erpm_max = erpm_max_raw * 1000.0f;  // Convert from kERPM to ERPM
        
#ifdef LV_REALDEVICE
        // Real device - apply to VESC
        uint8_t target_vesc_id = settings_wrapper_get_target_vesc_id();
        
        // Update status
        lv_label_set_text(settings_limits_status_label, "Applying limits to VESC...");
        
        // Apply limits using the vesc_limits module
        bool success = true;
        
        // Set current limits
        if (!vesc_limits_set_current_max(target_vesc_id, motor_current, battery_current)) {
            success = false;
        }
        
        // Set speed limit
        if (success && !vesc_limits_set_speed_max(target_vesc_id, erpm_max)) {
            success = false;
        }
        
        // Update status based on result
        if (success) {
            char buf[128];
            sprintf(buf, "РІСљвЂ¦ Applied: Mot %.1fA, Bat %.1fA, ERPM %dk",
                    motor_current, battery_current, (int)erpm_max_raw);
            lv_label_set_text(settings_limits_status_label, buf);
        } else {
            lv_label_set_text(settings_limits_status_label, "РІСњРЉ Failed to apply limits to VESC");
        }
#else
        // Simulator mode - just show confirmation
        char buf[128];
        sprintf(buf, "РІСљвЂ¦ Simulator: Values set - Mot %.1fA, Bat %.1fA, ERPM %dk",
                motor_current, battery_current, (int)erpm_max_raw);
        lv_label_set_text(settings_limits_status_label, buf);
#endif
    }
}

static void motor_current_plus_btn_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        int32_t current_value = lv_spinbox_get_value(settings_motor_current_spinbox);
        if (current_value < 2000) {
            lv_spinbox_increment(settings_motor_current_spinbox);
        }
    }
}

static void motor_current_minus_btn_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        int32_t current_value = lv_spinbox_get_value(settings_motor_current_spinbox);
        if (current_value > 50) {
            lv_spinbox_decrement(settings_motor_current_spinbox);
        }
    }
}

static void battery_current_plus_btn_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        int32_t current_value = lv_spinbox_get_value(settings_battery_current_spinbox);
        if (current_value < 2000) {
            lv_spinbox_increment(settings_battery_current_spinbox);
        }
    }
}

static void battery_current_minus_btn_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        int32_t current_value = lv_spinbox_get_value(settings_battery_current_spinbox);
        if (current_value > 0) {
            lv_spinbox_decrement(settings_battery_current_spinbox);
        }
    }
}

static void erpm_max_plus_btn_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        int32_t current_value = lv_spinbox_get_value(settings_erpm_max_spinbox);
        if (current_value < 2000) {
            lv_spinbox_increment(settings_erpm_max_spinbox);
        }
    }
}

static void erpm_max_minus_btn_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        int32_t current_value = lv_spinbox_get_value(settings_erpm_max_spinbox);
        if (current_value > 0) {
            lv_spinbox_decrement(settings_erpm_max_spinbox);
        }
    }
}

static void show_fps_switch_event_cb(lv_event_t *e) {
    if (lv_event_get_code(e) == LV_EVENT_VALUE_CHANGED) {
        settings_wrapper_set_show_fps(lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED));
    }
}

// Event handler for the Brightness gesture switch. Volatile setter + debounced
// commit (an nvs_commit straight from the LVGL thread freezes the screen), and
// the refresh pushes the new state into whichever theme is built right now.
static void brightness_gesture_switch_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        bool checked = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
        settings_wrapper_set_brightness_gesture_enabled_volatile(checked);
        debounced_commit_schedule(&s_brightness_gesture_commit,
                                  settings_wrapper_persist_brightness_gesture_enabled);
        dashboard_brightness_gesture_refresh();
    }
}

// Music widget switch: attach/detach the album-art / transport card without
// rebuilding the dashboard. The theme stays as it is; only the chrome hook runs.
static void music_widget_switch_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        bool checked = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
        settings_wrapper_set_music_widget_enabled_volatile(checked);
        debounced_commit_schedule(&s_music_widget_commit,
                                  settings_wrapper_persist_music_widget_enabled);
        dashboard_theme_reapply_chrome();
    }
}

// Transport buttons inside the music card. The card itself (art/title) stays;
// this only hides prev/play/next.
static void music_buttons_switch_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        bool checked = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
        settings_wrapper_set_music_buttons_enabled_volatile(checked);
        debounced_commit_schedule(&s_music_buttons_commit,
                                  settings_wrapper_persist_music_buttons_enabled);
        /* The dev_settings callback applies this live; no chrome rebuild. */
    }
}

// Event handler for Demo mode switch
static void demo_mode_switch_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        lv_obj_t *obj = lv_event_get_target(e);
        bool checked = lv_obj_has_state(obj, LV_STATE_CHECKED);
        dashboard_demo_set_active(checked);
    }
}

// Event handler for VESC Emulator switch. Persists to NVS; takes effect on
// next boot (the CAN driver vs simulated source is wired once in main.c).
static void vesc_emulator_switch_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        lv_obj_t *obj = lv_event_get_target(e);
        bool checked = lv_obj_has_state(obj, LV_STATE_CHECKED);
        settings_wrapper_set_vesc_emulator(checked);
    }
}

// Event handler for AA Auto-Connect switch. The actual reconnect loop lives
// on the BT agent (D1 Mini); the setter fires a callback in main.c that
// pushes AUTO_RECONNECT|0|1 over UART, so the flag takes effect immediately.
#if UI_HAS_ANDROID_AUTO
static void aa_autoconnect_switch_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        lv_obj_t *obj = lv_event_get_target(e);
        bool checked = lv_obj_has_state(obj, LV_STATE_CHECKED);
        settings_wrapper_set_aa_autoconnect(checked);
    }
}
#endif /* UI_HAS_ANDROID_AUTO */

// Event handler for Units switch. OFF = metric (km, km/h), ON = imperial
// (miles, mph). Persists immediately and re-skins every speed/distance readout
// + the static unit captions via dashboard_units_changed().
static void units_switch_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        lv_obj_t *obj = lv_event_get_target(e);
        bool checked = lv_obj_has_state(obj, LV_STATE_CHECKED);
        settings_wrapper_set_use_imperial(checked);
        dashboard_units_changed();
        settings_odometer_refresh();   /* caption is in km or mi */
        if (settings_info_label) {
            lv_label_set_text(settings_info_label,
                              checked ? "Units: miles / mph" : "Units: km / km/h");
        }
    }
}

// Event handler for Temperature units switch. OFF = Celsius, ON = Fahrenheit.
// Persists immediately and re-skins the temperature readouts + captions via
// dashboard_units_changed() (shared epoch with the km/miles toggle).
static void temp_unit_switch_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        lv_obj_t *obj = lv_event_get_target(e);
        bool checked = lv_obj_has_state(obj, LV_STATE_CHECKED);
        settings_wrapper_set_use_fahrenheit(checked);
        dashboard_units_changed();
        if (settings_info_label) {
            lv_label_set_text(settings_info_label,
                              checked ? "Temperature: Fahrenheit" : "Temperature: Celsius");
        }
    }
}

// Event handlers for Wheel Diameter spinbox
static void wheel_diameter_spinbox_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        int32_t value = lv_spinbox_get_value(settings_wheel_diameter_spinbox);
        settings_wrapper_set_wheel_diameter_mm((uint16_t)value);
    }
}

static void wheel_diameter_plus_btn_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        int32_t current_value = lv_spinbox_get_value(settings_wheel_diameter_spinbox);
        if (current_value < 2000) {
            lv_spinbox_increment(settings_wheel_diameter_spinbox);
        }
    }
}

static void wheel_diameter_minus_btn_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        int32_t current_value = lv_spinbox_get_value(settings_wheel_diameter_spinbox);
        if (current_value > 0) {
            lv_spinbox_decrement(settings_wheel_diameter_spinbox);
        }
    }
}

// Event handlers for Motor Poles spinbox
static void motor_poles_spinbox_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        int32_t value = lv_spinbox_get_value(settings_motor_poles_spinbox);
        settings_wrapper_set_motor_poles((uint8_t)value);
    }
}

static void motor_poles_plus_btn_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        int32_t current_value = lv_spinbox_get_value(settings_motor_poles_spinbox);
        if (current_value < 50) {
            lv_spinbox_increment(settings_motor_poles_spinbox);
        }
    }
}

static void motor_poles_minus_btn_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        int32_t current_value = lv_spinbox_get_value(settings_motor_poles_spinbox);
        if (current_value > 0) {
            lv_spinbox_decrement(settings_motor_poles_spinbox);
        }
    }
}

/* ===== QR codes screen РІР‚вЂќ connection info & OTA URL ============= */

/* Connection info comes from the qr_info component (so we don't have
 * to depend on `main/` and create a circular link). */
#ifdef LV_REALDEVICE
#include "qr_info.h"
#endif

static lv_obj_t *s_qr_screen = NULL;

static void qr_screen_destroy(void) {
    if (s_qr_screen) {
        lv_obj_del_async(s_qr_screen);
        s_qr_screen = NULL;
    }
}

static void qr_back_btn_event_cb(lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    lv_scr_load_anim(guider_ui.settings, LV_SCR_LOAD_ANIM_MOVE_TOP,
                     200, 200, false);
}

static void qr_screen_unloaded_event_cb(lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_SCREEN_UNLOADED) return;
    qr_screen_destroy();
}

/* Build one labelled QR tile: caption on top, QR in the middle, footer
 * with the plain-text value below. Returns nothing РІР‚вЂќ caller positions
 * the returned container. The container is a plain lv_obj_t parented
 * to `parent`, positioned absolutely. */
static void qr_tile_create(lv_obj_t *parent, int x, int y,
                           const char *caption,
                           const char *data, const char *footer)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_size(box, 340, 380);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x1a1f25), 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_radius(box, 12, 0);
    lv_obj_set_style_pad_all(box, 16, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *cap = lv_label_create(box);
    lv_label_set_text(cap, caption);
    lv_obj_set_style_text_color(cap, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(cap, UI_FONT_MENU, 0);
    lv_obj_align(cap, LV_ALIGN_TOP_MID, 0, 0);

    /* 260 px QR РІР‚вЂќ fits the box with room for caption + footer. Dark on
     * light, the canonical scannable combination. */
    lv_obj_t *qr = lv_qrcode_create(box, 260,
                                    lv_color_hex(0x000000),
                                    lv_color_hex(0xFFFFFF));
    lv_qrcode_update(qr, data, strlen(data));
    lv_obj_align(qr, LV_ALIGN_CENTER, 0, 6);
    /* 4 px white quiet zone around the modules РІР‚вЂќ scanners need it. */
    lv_obj_set_style_border_color(qr, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_width(qr, 4, 0);

    if (footer && footer[0]) {
        lv_obj_t *ft = lv_label_create(box);
        lv_label_set_text(ft, footer);
        lv_label_set_long_mode(ft, LV_LABEL_LONG_DOT);
        lv_obj_set_width(ft, 308);
        lv_obj_set_style_text_color(ft, lv_color_hex(0xa0a8b0), 0);
        lv_obj_set_style_text_font(ft, &lv_font_Orbitron_SemiBold_14, 0);
        lv_obj_set_style_text_align(ft, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(ft, LV_ALIGN_BOTTOM_MID, 0, 0);
    }
}

static void qr_open_btn_event_cb(lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    qr_screen_destroy();

    s_qr_screen = lv_obj_create(NULL);
    lv_obj_set_size(s_qr_screen, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_qr_screen, lv_color_hex(0x111111), 0);
    lv_obj_set_style_bg_opa(s_qr_screen, 255, 0);
    lv_obj_set_style_text_font(s_qr_screen, &lv_font_Orbitron_SemiBold_14, 0);
    lv_obj_clear_flag(s_qr_screen, LV_OBJ_FLAG_SCROLLABLE);

    /* Back button РІР‚вЂќ same style as the logs screen. */
    lv_obj_t *back_btn = lv_btn_create(s_qr_screen);
    lv_obj_set_pos(back_btn, 17, 14);
    lv_obj_set_size(back_btn, SETTINGS_FULL_W, 40);
    lv_obj_set_style_bg_color(back_btn, lv_color_hex(0x2a3440), 0);
    lv_obj_set_style_border_width(back_btn, 0, 0);
    lv_obj_set_style_radius(back_btn, 5, 0);
    lv_obj_t *back_lbl = lv_label_create(back_btn);
    lv_label_set_text(back_lbl, "Back to settings");
    lv_obj_set_style_text_color(back_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(back_lbl, UI_FONT_MENU, 0);
    lv_obj_center(back_lbl);
    lv_obj_add_event_cb(back_btn, qr_back_btn_event_cb,
                        LV_EVENT_CLICKED, NULL);

    char wifi_qr[160]  = "(no AP)";
    char wifi_foot[80] = "Wi-Fi not in AP mode";
    char ota_url[64]   = "(unavailable)";
    char ota_foot[80]  = "OTA HTTP server is off";

#ifdef LV_REALDEVICE
    char tmp[160];
    if (qr_info_get_wifi_qr(tmp, sizeof(tmp))) {
        strlcpy(wifi_qr, tmp, sizeof(wifi_qr));
        /* For the footer caption, parse out S: and show the bare SSID
         * rather than the full WIFI: URI РІР‚вЂќ friendlier to read. */
        const char *s = strstr(tmp, "S:");
        if (s) {
            s += 2;
            const char *end = strchr(s, ';');
            size_t n = end ? (size_t)(end - s) : strlen(s);
            if (n >= sizeof(wifi_foot)) n = sizeof(wifi_foot) - 1;
            memcpy(wifi_foot, s, n);
            wifi_foot[n] = '\0';
        }
    }
    if (qr_info_get_ota_url(tmp, sizeof(tmp))) {
        strlcpy(ota_url, tmp, sizeof(ota_url));
        strlcpy(ota_foot, tmp, sizeof(ota_foot));
    }
#endif

    /* Two 340-wide tiles, 20 px outer + 20 px gap. (340*2 + 20*3 = 740) */
    qr_tile_create(s_qr_screen,  30, 70, "Wi-Fi",        wifi_qr, wifi_foot);
    qr_tile_create(s_qr_screen, 430, 70, "Firmware OTA", ota_url, ota_foot);

    lv_obj_add_event_cb(s_qr_screen, qr_screen_unloaded_event_cb,
                        LV_EVENT_SCREEN_UNLOADED, NULL);

    lv_scr_load_anim(s_qr_screen, LV_SCR_LOAD_ANIM_MOVE_BOTTOM,
                     200, 0, false);
}

#ifdef LV_REALDEVICE
/* "Previous firmware" РІР‚вЂќ boot the other OTA slot.
 *
 * Two taps, because it reboots: the first arms the button and relabels it, the
 * second writes otadata and restarts. Armed state is dropped when the button
 * goes away (the Settings screen is rebuilt on every entry), which is what the
 * DELETE handler is for РІР‚вЂќ a timer left pointing at a freed label is a much
 * worse bug than a button that stays armed. */
static lv_obj_t   *s_fw_slot_lbl;
static lv_timer_t *s_fw_slot_timer;
static bool        s_fw_slot_armed;

static void fw_slot_disarm(void)
{
    s_fw_slot_armed = false;
    if (s_fw_slot_timer) { lv_timer_del(s_fw_slot_timer); s_fw_slot_timer = NULL; }
    if (s_fw_slot_lbl)   lv_label_set_text(s_fw_slot_lbl, "Switch");
}

static void fw_slot_timer_cb(lv_timer_t *t)
{
    (void)t;
    fw_slot_disarm();
}

static void fw_slot_deleted_cb(lv_event_t *e)
{
    (void)e;
    s_fw_slot_lbl = NULL;
    s_fw_slot_armed = false;
    if (s_fw_slot_timer) { lv_timer_del(s_fw_slot_timer); s_fw_slot_timer = NULL; }
}

static void fw_slot_btn_event_cb(lv_event_t *e)
{
    (void)e;
    if (!s_fw_slot_armed) {
        s_fw_slot_armed = true;
        if (s_fw_slot_lbl) lv_label_set_text(s_fw_slot_lbl, "Tap to reboot");
        if (s_fw_slot_timer) lv_timer_del(s_fw_slot_timer);
        s_fw_slot_timer = lv_timer_create(fw_slot_timer_cb, 5000, NULL);
        return;
    }
    if (fw_slots_boot_other() == ESP_OK) {
        settings_wrapper_apply_restart();     /* does not return on device */
    } else {
        fw_slot_disarm();
        if (settings_info_label) {
            lv_label_set_text(settings_info_label,
                              "Other slot holds no bootable firmware");
        }
    }
}
#endif /* LV_REALDEVICE */

// Event handler for "Reset trip" РІР‚вЂќ zero trip / Ah without touching settings.
// Sometimes the trip doesn't auto-reset on battery swap, so a manual button.
static void reset_trip_button_event_cb(lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
#if defined(LV_REALDEVICE) || defined(RPI3A_PORT)
    extern void battery_calc_reset_trip_and_ah(void);
    battery_calc_reset_trip_and_ah();
#endif
    if (settings_info_label) {
        lv_label_set_text(settings_info_label, "Trip reset");
    }
}

// Event handler for Reset button
static void reset_button_event_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        // Reset all settings to defaults
        settings_wrapper_set_target_vesc_id(10);
        settings_wrapper_set_second_head_enabled(false);
        settings_wrapper_set_second_head_id(11);
        settings_wrapper_set_can_speed_index(3); // 1000 kbps
        settings_wrapper_set_brightness(80);
        settings_wrapper_set_controller_id(2);
        settings_wrapper_set_battery_capacity(15.0f);
        settings_wrapper_set_battery_calc_mode(0); // Direct
        settings_wrapper_set_show_fps(false);
        settings_wrapper_set_wheel_diameter_mm(200); // 200mm
        settings_wrapper_set_motor_poles(7); // Standard for VESC
        settings_wrapper_set_power_max_kw(4.5f);
        settings_wrapper_set_voltage_offset(0.0f);  // show the real voltage
        settings_wrapper_set_voltage_multiplier(1.0f); // unscaled
        settings_wrapper_set_dashboard_theme(0); // Cockpit
        settings_wrapper_set_splash_loops(1);     // play boot splash once
        settings_wrapper_set_display_flip(false); // normal orientation
        settings_wrapper_set_phone_screen(0);     // 3-finger gesture shows AA
        settings_wrapper_set_brightness_gesture_enabled(true);
        settings_wrapper_set_music_widget_enabled(true);
        settings_wrapper_set_music_buttons_enabled(true);

        /* Update UI elements. Target VESC ID, the second head, the display's
         * own CAN id and the bus speed live on the VESC link screen now РІР‚вЂќ it
         * is rebuilt from the store every time it opens, so the writes above
         * are all they need. */
        if (settings_theme_dropdown) {
            lv_dropdown_set_selected(settings_theme_dropdown, 0);
        }
        if (settings_splash_loops_dropdown) {
            lv_dropdown_set_selected(settings_splash_loops_dropdown, splash_loops_to_index(1));
        }
#if UI_HAS_ANDROID_AUTO
        if (settings_phone_screen_dropdown) {
            lv_dropdown_set_selected(settings_phone_screen_dropdown, 0);
        }
#endif
        if (settings_display_flip_switch) {
            lv_obj_clear_state(settings_display_flip_switch, LV_STATE_CHECKED);
        }
        if (settings_brightness_gesture_switch) {
            lv_obj_add_state(settings_brightness_gesture_switch, LV_STATE_CHECKED);
        }
        if (settings_music_widget_switch) {
            lv_obj_add_state(settings_music_widget_switch, LV_STATE_CHECKED);
        }
        if (settings_music_buttons_switch) {
            lv_obj_add_state(settings_music_buttons_switch, LV_STATE_CHECKED);
        }
        dashboard_theme_set(0);   // live-switch back to cockpit
        /* dashboard_theme_set no-ops when cockpit is already active, so push the
         * restored gesture state in explicitly. */
        dashboard_brightness_gesture_refresh();
        if (settings_brightness_slider) {
            lv_slider_set_value(settings_brightness_slider, 80, LV_ANIM_ON);
        }
        if (s_battery_capacity_field.label) num_field_set(&s_battery_capacity_field, 150); // 15.0 Ah
        if (settings_battery_calc_mode_dropdown) {
            lv_dropdown_set_selected(settings_battery_calc_mode_dropdown, 0);
        }
        if (settings_show_fps_switch) {
            lv_obj_clear_state(settings_show_fps_switch, LV_STATE_CHECKED);
        }
        if (settings_wheel_diameter_spinbox) {
            lv_spinbox_set_value(settings_wheel_diameter_spinbox, 200); // 200mm
        }
        if (settings_motor_poles_spinbox) {
            lv_spinbox_set_value(settings_motor_poles_spinbox, 7); // Standard for VESC
        }
        if (s_power_max_field.label)        num_field_set(&s_power_max_field, 45); // 4.5 kW
        if (s_voltage_offset_field.label)   num_field_set(&s_voltage_offset_field, 0); // real voltage
        if (s_voltage_multiplier_field.label) num_field_set(&s_voltage_multiplier_field, 100); // 1.00x
        cockpit_refresh_power_max_label();

        /* Cockpit: fps_text removed РІР‚вЂќ nothing to toggle visibility on. */
        // if (guider_ui.dashboard_Classic_fps_text) {
        //     lv_obj_clear_flag(guider_ui.dashboard_Classic_fps_text, LV_OBJ_FLAG_HIDDEN);
        // }

        // Update info
        lv_label_set_text(settings_info_label, "Settings reset to defaults!");
    }
}

/* On-device file browser РІР‚вЂќ strong impl lives in main/files_screen.c (pulled
 * in via files_screen_link_anchor referenced from main.c). The weak stub below
 * keeps vesc_ui linkable on its own and lets the desktop simulator build (it
 * just logs a tap). */
__attribute__((weak)) void files_screen_show(void)
{
    printf("files_screen_show (no impl linked)\n");
}

static void settings_files_button_event_cb(lv_event_t *e)
{
    (void)e;
    files_screen_show();
}

// Initialize settings UI - called from custom_init or when settings screen loads
static void pas_open_btn_event_cb(lv_event_t *e) {
    (void)e;
    show_pas_settings();   /* opens the on-device PAS screen (custom/pas_screen.c) */
}

static void vesc_link_open_btn_event_cb(lv_event_t *e)
{
    (void)e;
    show_vesc_link_settings();
}

static void speed_open_btn_event_cb(lv_event_t *e) {
    (void)e;
    show_speed_settings(); /* opens the wheel-speed sensor screen (custom/speed_screen.c) */
}

static void bms_open_btn_event_cb(lv_event_t *e) {
    (void)e;
    show_bms_settings(); /* battery state + JK-BMS pairing (custom/bms_screen.c) */
}

static void odo_set_btn_event_cb(lv_event_t *e) {
    (void)e;
    show_odo_set_dialog(); /* modal editor (custom/odo_dialog.c) */
}

void settings_odometer_refresh(void)
{
    if (!settings_odometer_label) return;
    /* The label belongs to the Settings screen; it is rebuilt on every entry,
     * and this is only called from the dialog that sits on top of it. */
    if (lv_scr_act() != guider_ui.settings) return;

    char cap[48];
    odo_settings_summary(cap, (int)sizeof cap);
    lv_label_set_text(settings_odometer_label, cap);
}

#ifdef LV_REALDEVICE
/* CAN bus health readout next to the firmware-version block. The label is
 * (re)created by every settings_ui_init; the 1 Hz timer is global and gated
 * on the settings screen being active РІР‚вЂќ same DIRECT-render rule as
 * vesc_ui_updater (never write widgets on an inactive screen; it also keeps
 * the timer off the dangling label after the screen was deleted, since the
 * pointer is refreshed on each rebuild before Settings can be shown again). */
static lv_obj_t   *settings_can_health_label = NULL;
static lv_timer_t *s_can_health_tmr = NULL;
/* Dedup cache РІР‚вЂќ set_text invalidates unconditionally, so skip no-op rewrites.
 * Cleared whenever the label is (re)created (settings_ui_init), otherwise a
 * rebuilt screen would keep an empty label until the text happens to change.
 * The text itself comes from whichever transport is live (CAN error counters
 * or the BLE link state), so the dedup is on the string, not on counters. */
static char s_can_health_last[80] = "";

static void settings_can_health_refresh(void)
{
    if (!settings_can_health_label) return;

    char buf[80];
    if (!vesc_link_health_text(buf, sizeof(buf))) return;
    if (strcmp(buf, s_can_health_last) == 0) return;
    snprintf(s_can_health_last, sizeof(s_can_health_last), "%s", buf);
    lv_label_set_text(settings_can_health_label, buf);
}

static void settings_can_health_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (lv_scr_act() != guider_ui.settings) return;
    settings_can_health_refresh();
}
#endif /* LV_REALDEVICE */

void settings_ui_init(lv_ui *ui) {
    if (!ui || !ui->settings) {
        return;
    }
    
    /* Guard: skip re-init only if our widgets still belong to the current
     * ui->settings. setup_scr_settings re-creates ui->settings via
     * lv_obj_create(NULL) every time settings_del=true, and gui_guider's
     * ui_load_scr_animation never resets settings_del after calling
     * setup_scr. So if the user enters Settings, toggles AA/VESC mode (which
     * bypasses the "Back to dashboard" path that would have cleared the
     * flag), then re-enters Settings, ui->settings is fresh but our static
     * pointers still reference orphaned widgets on the old screen. Without
     * the parent check the early-return would leave only the generated
     * "Back to dashboard" button visible. */
    if (s_settings_pages[0] != NULL &&
        lv_obj_get_parent(s_settings_pages[0]) == ui->settings) {
        return;
    }
    
    // Initialize modules
    settings_wrapper_init();

    /* Use Orbitron as the global default LVGL theme font across all screens. */
    lv_disp_t *disp = lv_disp_get_default();
    if (disp) {
        lv_disp_set_theme(disp,
                          lv_theme_default_init(disp,
                                                lv_color_hex(0x00E676),
                                                lv_color_hex(0x38BDF8),
                                                true,
                                                &lv_font_Orbitron_SemiBold_14));
    }
    
#ifdef LV_REALDEVICE
    // Initialize vesc_limits only on real device
    vesc_limits_init();
#endif
    
    /* Get current settings. Everything about reaching the controller - target
     * id, second head, this display's own CAN id, bus speed - lives on the
     * VESC link screen now (custom/vesc_link_screen.c): one screen per
     * decision beats five unrelated numbers scattered down a list. */
    uint8_t brightness = settings_wrapper_get_brightness();
    float battery_capacity = settings_wrapper_get_battery_capacity();
    uint8_t battery_calc_mode = settings_wrapper_get_battery_calc_mode();

    /* Reposition the generated exit button into the SPS HUD top-right header
     * bar as a crisp bordered pill, preserving its GUI Guider nav callback. */
    if (ui->settings_exit_button) {
        lv_coord_t bw = SETTINGS_NARROW ? 112 : 126;
        lv_coord_t bh = SETTINGS_NARROW ? 32 : 34;
        lv_obj_set_pos(ui->settings_exit_button, UI_W - bw - 14, (SETTINGS_HEADER_H - bh) / 2);
        lv_obj_set_size(ui->settings_exit_button, bw, bh);
        lv_obj_set_style_bg_color(ui->settings_exit_button, lv_color_hex(0x141820), 0);
        lv_obj_set_style_bg_color(ui->settings_exit_button, lv_color_hex(0x252C38), LV_STATE_PRESSED);
        lv_obj_set_style_border_color(ui->settings_exit_button, lv_color_hex(0x2A313D), 0);
        lv_obj_set_style_border_width(ui->settings_exit_button, 1, 0);
        lv_obj_set_style_radius(ui->settings_exit_button, 6, 0);
        lv_obj_set_style_shadow_width(ui->settings_exit_button, 0, 0);
        lv_obj_set_style_text_color(ui->settings_exit_button, lv_color_hex(0xF4F7FA), 0);
        lv_obj_set_style_text_font(ui->settings_exit_button, &lv_font_Orbitron_SemiBold_14, 0);
        if (ui->settings_exit_button_label) {
            lv_label_set_text(ui->settings_exit_button_label, "BACK");
        }
    }

    settings_tabs_build(ui->settings);
    int s_page_y[SETTINGS_TAB_COUNT];
    for (int i = 0; i < SETTINGS_TAB_COUNT; i++) s_page_y[i] = SETTINGS_PAGE_TOP_PAD;
    int s_page_cur = SETTINGS_TAB_CONNECTION;
    lv_obj_t *parent = s_settings_pages[s_page_cur];
    int y_pos = s_page_y[s_page_cur];

    SETTINGS_GROUP(SETTINGS_TAB_CONNECTION);

    // ========== VESC link (CAN vs Bluetooth) ==========
    // Opens the dedicated link screen: transport selector, VESC Express
    // pairing and the live link state. The paired adapter lives in its own
    // "vescble" NVS namespace, so it survives the settings Reset button the
    // same way the sensors do.
    settings_heading_create(parent, y_pos, "VESC link");
    {
        lv_obj_t *lnk_btn = lv_btn_create(parent);
        lv_obj_set_pos(lnk_btn, SETTINGS_OPEN_X, y_pos + 8);
        lv_obj_set_size(lnk_btn, SETTINGS_OPEN_W, 44);
        lv_obj_set_style_bg_color(lnk_btn, lv_color_hex(0x00a9ff), 0);
        lv_obj_set_style_radius(lnk_btn, 8, 0);
        lv_obj_t *lnk_lbl = lv_label_create(lnk_btn);
        lv_label_set_text(lnk_lbl, "Open");
        lv_obj_center(lnk_lbl);
        lv_obj_add_event_cb(lnk_btn, vesc_link_open_btn_event_cb, LV_EVENT_CLICKED, NULL);
    }
    y_pos += SETTINGS_ROW_H;

    SETTINGS_GROUP(SETTINGS_TAB_DISPLAY);

    // ========== Dashboard Theme Dropdown ==========
    // Options are built from the dashboard-theme registry, so any theme added
    // (via theme_*_register in custom_init_once) shows up here automatically.
    settings_theme_label = settings_heading_create(parent, y_pos, "Dashboard theme:");

    char theme_opts[192];
    size_t theme_off = 0;
    int theme_n = dashboard_theme_count();
    for (int i = 0; i < theme_n && theme_off < sizeof(theme_opts); i++) {
        const dashboard_theme_t *t = dashboard_theme_get(i);
        theme_off += snprintf(theme_opts + theme_off, sizeof(theme_opts) - theme_off,
                              "%s%s", i ? "\n" : "", (t && t->name) ? t->name : "?");
    }
    if (theme_n == 0) snprintf(theme_opts, sizeof(theme_opts), "Cockpit");

    settings_theme_dropdown = lv_dropdown_create(parent);
    lv_dropdown_set_options(settings_theme_dropdown, theme_opts);
    int active_theme = dashboard_theme_active_index();
    lv_dropdown_set_selected(settings_theme_dropdown, active_theme < 0 ? 0 : active_theme);
    lv_obj_set_pos(settings_theme_dropdown, SETTINGS_WIDE_X, y_pos + 5);
    lv_obj_set_size(settings_theme_dropdown, SETTINGS_WIDE_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_theme_dropdown, lv_color_hex(0x2a3440), 0);
    lv_obj_set_style_text_color(settings_theme_dropdown, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_theme_dropdown, UI_FONT_MENU, 0);
    ui_dropdown_fit_font(settings_theme_dropdown);
    lv_obj_set_style_border_width(settings_theme_dropdown, 0, 0);
    lv_obj_set_style_radius(settings_theme_dropdown, 8, 0);
    lv_obj_add_event_cb(settings_theme_dropdown, theme_dropdown_event_cb, LV_EVENT_VALUE_CHANGED, NULL);

    y_pos += SETTINGS_ROW_H;

    // ========== Boot Splash Repeats ==========
    settings_splash_loops_label = settings_heading_create(parent, y_pos, "Boot splash repeats:");

    settings_splash_loops_dropdown = lv_dropdown_create(parent);
    lv_dropdown_set_options(settings_splash_loops_dropdown, "Off\n1\n2\n3\n5");
    lv_dropdown_set_selected(settings_splash_loops_dropdown,
                             splash_loops_to_index(settings_wrapper_get_splash_loops()));
    lv_obj_set_pos(settings_splash_loops_dropdown, SETTINGS_WIDE_X, y_pos + 5);
    lv_obj_set_size(settings_splash_loops_dropdown, SETTINGS_WIDE_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_splash_loops_dropdown, lv_color_hex(0x2a3440), 0);
    lv_obj_set_style_text_color(settings_splash_loops_dropdown, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_splash_loops_dropdown, UI_FONT_MENU, 0);
    ui_dropdown_fit_font(settings_splash_loops_dropdown);
    lv_obj_set_style_border_width(settings_splash_loops_dropdown, 0, 0);
    lv_obj_set_style_radius(settings_splash_loops_dropdown, 8, 0);
    lv_obj_add_event_cb(settings_splash_loops_dropdown, splash_loops_dropdown_event_cb, LV_EVENT_VALUE_CHANGED, NULL);

    y_pos += SETTINGS_ROW_H;

#if UI_HAS_ANDROID_AUTO
    SETTINGS_GROUP(SETTINGS_TAB_CONNECTION);

    // ========== Phone screen (what the 3-finger gesture shows) ==========
    settings_phone_screen_label = settings_heading_create(parent, y_pos, "Phone screen (3-finger):");

    settings_phone_screen_dropdown = lv_dropdown_create(parent);
    lv_dropdown_set_options(settings_phone_screen_dropdown, "Android Auto\nNavigator");
    lv_dropdown_set_selected(settings_phone_screen_dropdown,
                             settings_wrapper_get_phone_screen() == 1 ? 1 : 0);
    lv_obj_set_pos(settings_phone_screen_dropdown, SETTINGS_WIDE_X, y_pos + 5);
    lv_obj_set_size(settings_phone_screen_dropdown, SETTINGS_WIDE_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_phone_screen_dropdown, lv_color_hex(0x2a3440), 0);
    lv_obj_set_style_text_color(settings_phone_screen_dropdown, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_phone_screen_dropdown, UI_FONT_MENU, 0);
    ui_dropdown_fit_font(settings_phone_screen_dropdown);
    lv_obj_set_style_border_width(settings_phone_screen_dropdown, 0, 0);
    lv_obj_set_style_radius(settings_phone_screen_dropdown, 8, 0);
    lv_obj_add_event_cb(settings_phone_screen_dropdown, phone_screen_dropdown_event_cb, LV_EVENT_VALUE_CHANGED, NULL);

    y_pos += SETTINGS_ROW_H;
#endif /* UI_HAS_ANDROID_AUTO */

    SETTINGS_GROUP(SETTINGS_TAB_DISPLAY);

    // ========== Flip screen 180 (upside-down mounting) ==========
    settings_display_flip_label = settings_heading_create(parent, y_pos, "Flip screen 180 (reboot):");
    settings_display_flip_switch = lv_switch_create(parent);
    lv_obj_set_pos(settings_display_flip_switch, SETTINGS_SWITCH_X, y_pos + 15);
    lv_obj_set_size(settings_display_flip_switch, SETTINGS_SW_W, SETTINGS_SW_H);
    if (settings_wrapper_get_display_flip()) {
        lv_obj_add_state(settings_display_flip_switch, LV_STATE_CHECKED);
    }
    lv_obj_set_style_bg_color(settings_display_flip_switch, lv_color_hex(0x2a3440), LV_PART_MAIN);
    lv_obj_set_style_bg_color(settings_display_flip_switch, lv_color_hex(0x00a9ff),
                              LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(settings_display_flip_switch, display_flip_switch_event_cb,
                        LV_EVENT_VALUE_CHANGED, NULL);
    y_pos += SETTINGS_ROW_H;

    SETTINGS_GROUP(SETTINGS_TAB_BIKE);

    // ========== Battery Capacity ==========
    settings_battery_capacity_label = settings_heading_create(parent, y_pos, "Battery Capacity (Ah):");
    s_battery_capacity_field = (num_field_t){
        .value = (int)(battery_capacity * 10.0f),
        .min = 10, .max = 2000, .step = 1, .decimals = 1,
        .on_change = battery_capacity_on_change,
    };
    settings_battery_capacity_minus_btn = settings_step_btn_create(parent,
        SETTINGS_MINUS_X, y_pos + 5, "-", 0xff4444, battery_capacity_minus_btn_event_cb);
    settings_value_label_init(parent, &s_battery_capacity_field, y_pos + 5, 0xffa500);
    settings_battery_capacity_plus_btn = settings_step_btn_create(parent,
        SETTINGS_PLUS_X, y_pos + 5, "+", 0x00a9ff, battery_capacity_plus_btn_event_cb);
    y_pos += SETTINGS_ROW_H;

    // ========== Hidden voltage (offset) ==========
    // The dashboard draws the pack voltage minus this many volts; 0 = off.
    // Tapping the voltage readout reveals the real value for 10 s.
    settings_heading_create(parent, y_pos, "Voltage offset (V):");
    s_voltage_offset_field = (num_field_t){
        .value = (int)(settings_wrapper_get_voltage_offset() * 10.0f + 0.5f),
        .min = 0, .max = 1000, .step = 5, .decimals = 1,
        .on_change = voltage_offset_on_change,
    };
    settings_step_btn_create(parent, SETTINGS_MINUS_X, y_pos + 5, "-", 0xff4444,
                             voltage_offset_minus_btn_event_cb);
    settings_value_label_init(parent, &s_voltage_offset_field, y_pos + 5, 0xffa500);
    settings_step_btn_create(parent, SETTINGS_PLUS_X, y_pos + 5, "+", 0x00a9ff,
                             voltage_offset_plus_btn_event_cb);
    y_pos += SETTINGS_ROW_H;

    // ========== Displayed voltage multiplier (step 0.01) ==========
    // Shown voltage = real voltage * multiplier - offset; 1.00 = neutral.
    settings_heading_create(parent, y_pos, "Voltage multiplier:");
    s_voltage_multiplier_field = (num_field_t){
        .value = (int)(settings_wrapper_get_voltage_multiplier() * 100.0f + 0.5f),
        .min = 10, .max = 1000, .step = 1, .decimals = 2,
        .on_change = voltage_multiplier_on_change,
    };
    settings_step_btn_create(parent, SETTINGS_MINUS_X, y_pos + 5, "-", 0xff4444,
                             voltage_multiplier_minus_btn_event_cb);
    settings_value_label_init(parent, &s_voltage_multiplier_field, y_pos + 5, 0xffa500);
    settings_step_btn_create(parent, SETTINGS_PLUS_X, y_pos + 5, "+", 0x00a9ff,
                             voltage_multiplier_plus_btn_event_cb);

    {
        lv_obj_t *voff_hint = lv_label_create(parent);
        lv_label_set_text(voff_hint,
                          "Shown = real * multiplier - offset. 1.00 / 0 = off. Tap voltage on dashboard to reveal for 10 s");
        lv_label_set_long_mode(voff_hint, LV_LABEL_LONG_WRAP);
        lv_obj_set_pos(voff_hint, SETTINGS_MARGIN, y_pos + 56);
        lv_obj_set_width(voff_hint, SETTINGS_FULL_W);
        lv_obj_set_style_text_color(voff_hint, lv_color_hex(0x6B7485), 0);
        lv_obj_set_style_text_font(voff_hint, &lv_font_Orbitron_SemiBold_12, 0);
    }
    y_pos += SETTINGS_ROW_H + 34;
    
    // ========== Battery Calculation Mode Dropdown ==========
    settings_battery_calc_mode_label = settings_heading_create(parent, y_pos, "Battery Calculation:");

    settings_battery_calc_mode_dropdown = lv_dropdown_create(parent);
    lv_dropdown_set_options(settings_battery_calc_mode_dropdown, "Direct from Controller\nSmart Calculation\nJK-BMS (BLE)");
    lv_dropdown_set_selected(settings_battery_calc_mode_dropdown,
                             (battery_calc_mode > 2) ? 0 : battery_calc_mode);
    lv_obj_set_pos(settings_battery_calc_mode_dropdown, SETTINGS_WIDE_X, y_pos + 5);
    lv_obj_set_size(settings_battery_calc_mode_dropdown, SETTINGS_WIDE_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_battery_calc_mode_dropdown, lv_color_hex(0x2a3440), 0);
    lv_obj_set_style_text_color(settings_battery_calc_mode_dropdown, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_battery_calc_mode_dropdown, UI_FONT_MENU, 0);
    ui_dropdown_fit_font(settings_battery_calc_mode_dropdown);
    lv_obj_set_style_border_width(settings_battery_calc_mode_dropdown, 0, 0);
    lv_obj_set_style_radius(settings_battery_calc_mode_dropdown, 8, 0);
    lv_obj_add_event_cb(settings_battery_calc_mode_dropdown, battery_calc_mode_dropdown_event_cb, LV_EVENT_VALUE_CHANGED, NULL);

    y_pos += SETTINGS_ROW_H;

    // ========== Battery monitor (JK-BMS over BLE) ==========
    // Opens the battery state screen (also reachable by tapping the battery
    // percentage on the dashboard). Pairing lives there because it needs the
    // scan list; this row is the "Settings -> Battery" entry point.
    settings_heading_create(parent, y_pos, "Battery monitor (JK-BMS)");
    {
        lv_obj_t *bms_btn = lv_btn_create(parent);
        lv_obj_set_pos(bms_btn, SETTINGS_OPEN_X, y_pos + 8);
        lv_obj_set_size(bms_btn, SETTINGS_OPEN_W, 44);
        lv_obj_set_style_bg_color(bms_btn, lv_color_hex(0x00a9ff), 0);
        lv_obj_set_style_radius(bms_btn, 8, 0);
        lv_obj_t *bms_lbl = lv_label_create(bms_btn);
        lv_label_set_text(bms_lbl, "Open");
        lv_obj_center(bms_lbl);
        lv_obj_add_event_cb(bms_btn, bms_open_btn_event_cb, LV_EVENT_CLICKED, NULL);
    }
    y_pos += SETTINGS_ROW_H;

    SETTINGS_GROUP(SETTINGS_TAB_DISPLAY);

    // ========== Power Max (kW) ==========
    // Full-scale value for the cockpit power bar РІР‚вЂќ drives both bar fill ratio
    // and the "X.X KW" label next to it.
    float power_max_kw = settings_wrapper_get_power_max_kw();

    settings_power_max_label = settings_heading_create(parent, y_pos, "Power Max (kW):");
    s_power_max_field = (num_field_t){
        .value = (int)(power_max_kw * 10.0f + 0.5f),
        .min = 1, .max = 1000, .step = 1, .decimals = 1,
        .on_change = power_max_on_change,
    };
    settings_power_max_minus_btn = settings_step_btn_create(parent,
        SETTINGS_MINUS_X, y_pos + 5, "-", 0xff4444, power_max_minus_btn_event_cb);
    settings_value_label_init(parent, &s_power_max_field, y_pos + 5, 0xffa500);
    settings_power_max_plus_btn = settings_step_btn_create(parent,
        SETTINGS_PLUS_X, y_pos + 5, "+", 0x00a9ff, power_max_plus_btn_event_cb);
    y_pos += SETTINGS_ROW_H;

#if !defined(ENABLE_WALL_CLOCK) || ENABLE_WALL_CLOCK
    SETTINGS_GROUP(SETTINGS_TAB_SYSTEM);

    // ========== Wall clock (Time of day) ==========
    uint32_t clock_now = settings_wrapper_get_clock_secs_of_day();
    int      clock_h_now = (int)(clock_now / 3600u);
    int      clock_m_now = (int)((clock_now / 60u) % 60u);
    /* Hours cluster РІР‚вЂќ placed in the gap between heading and the minutes
     * cluster on the right. Mirrors the SETTINGS_*_X spacing pattern but
     * shifted ~250 px to the left so the row fits in 800 px. */
    /* Scaled like every other column anchor here (ui_geom.h): at 480 the
     * literal 470 would land on top of the minutes cluster, which starts at
     * SETTINGS_MINUS_X. */
    /* Seven controls in one row. Scaling the 800-px anchors (UI_SX) is not
     * enough on the 480 panel: measured there, the hours cluster lands on the
     * minutes one and on itself РІР‚вЂќ 7 overlapping pairs, because the clusters
     * keep their 800-px spans while the row loses 40 % of its width. So on the
     * narrow panel the whole row is laid out from the right edge leftwards,
     * with a value field narrow enough ("23" needs ~20 px) to leave gaps. */
    const int CLK_VAL_W   = SETTINGS_NARROW ? 56 : SETTINGS_VAL_W;
    const int CLK_GAP     = SETTINGS_NARROW ? 4 : 10;
    const int CLK_M_PLUS_X  = SETTINGS_PLUS_X;
    const int CLK_M_VAL_X   = SETTINGS_NARROW ? CLK_M_PLUS_X - CLK_GAP - CLK_VAL_W
                                              : SETTINGS_VAL_X;
    const int CLK_M_MINUS_X = SETTINGS_NARROW ? CLK_M_VAL_X - CLK_GAP - SETTINGS_BTN_W
                                              : SETTINGS_MINUS_X;
    const int CLK_COLON_X   = SETTINGS_NARROW ? CLK_M_MINUS_X - CLK_GAP - 8
                                              : UI_SX(537);
    const int CLK_H_PLUS_X  = SETTINGS_NARROW ? CLK_COLON_X - CLK_GAP - SETTINGS_BTN_W
                                              : UI_SX(470);
    const int CLK_H_VAL_X   = SETTINGS_NARROW ? CLK_H_PLUS_X - CLK_GAP - CLK_VAL_W
                                              : UI_SX(370);
    const int CLK_H_MINUS_X = SETTINGS_NARROW ? CLK_H_VAL_X - CLK_GAP - SETTINGS_BTN_W
                                              : UI_SX(300);
    settings_clock_heading_label = settings_heading_create(parent, y_pos, "Time:");
    s_clock_hour_field = (num_field_t){
        .value = clock_h_now, .min = 0, .max = 23, .step = 1, .decimals = 0,
        .on_change = clock_hour_on_change,
    };
    settings_clock_h_minus_btn = settings_step_btn_create(parent,
        CLK_H_MINUS_X, y_pos + 5, "-", 0xff4444, clock_h_minus_btn_event_cb);
    s_clock_hour_field.label = lv_label_create(parent);
    lv_obj_set_pos(s_clock_hour_field.label, CLK_H_VAL_X, y_pos + 5);
    lv_obj_set_size(s_clock_hour_field.label, CLK_VAL_W, SETTINGS_CTRL_H);
    lv_obj_set_style_text_color(s_clock_hour_field.label, lv_color_hex(0xB6FF2E), 0);
    lv_obj_set_style_text_font(s_clock_hour_field.label, UI_FONT_MENU, 0);
    lv_obj_set_style_text_align(s_clock_hour_field.label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_top(s_clock_hour_field.label, 11, 0);
    num_field_refresh(&s_clock_hour_field);
    settings_clock_h_plus_btn = settings_step_btn_create(parent,
        CLK_H_PLUS_X, y_pos + 5, "+", 0x00a9ff, clock_h_plus_btn_event_cb);

    /* ':' separator between H and M clusters. */
    settings_clock_colon_label = lv_label_create(parent);
    lv_label_set_text(settings_clock_colon_label, ":");
    lv_obj_set_pos(settings_clock_colon_label, CLK_COLON_X, y_pos + 16);
    lv_obj_set_style_text_color(settings_clock_colon_label, lv_color_hex(0xB6FF2E), 0);
    lv_obj_set_style_text_font(settings_clock_colon_label, UI_FONT_MENU, 0);

    /* Minutes cluster РІР‚вЂќ same right-edge anchors used by the other rows. */
    s_clock_min_field = (num_field_t){
        .value = clock_m_now, .min = 0, .max = 59, .step = 1, .decimals = 0,
        .on_change = clock_min_on_change,
    };
    settings_clock_m_minus_btn = settings_step_btn_create(parent,
        CLK_M_MINUS_X, y_pos + 5, "-", 0xff4444, clock_m_minus_btn_event_cb);
    settings_value_label_init(parent, &s_clock_min_field, y_pos + 5, 0xB6FF2E);
    if (SETTINGS_NARROW) {
        lv_obj_set_pos(s_clock_min_field.label, CLK_M_VAL_X, y_pos + 5);
        lv_obj_set_width(s_clock_min_field.label, CLK_VAL_W);
    }
    settings_clock_m_plus_btn = settings_step_btn_create(parent,
        CLK_M_PLUS_X, y_pos + 5, "+", 0x00a9ff, clock_m_plus_btn_event_cb);
    y_pos += SETTINGS_ROW_H;
#endif  /* ENABLE_WALL_CLOCK */

    /*
    // ========== VESC LIMITS SECTION ==========
    // Title
    settings_limits_title_label = lv_label_create(parent);
    lv_label_set_text(settings_limits_title_label, "=== VESC Motor Limits ===");
    lv_obj_set_pos(settings_limits_title_label, 20, y_pos);
    lv_obj_set_style_text_color(settings_limits_title_label, lv_color_hex(0xffa500), 0);
    lv_obj_set_style_text_font(settings_limits_title_label, UI_FONT_MENU, 0);
    
    y_pos += 35;
    
    // Read Limits Button
    settings_read_limits_btn = lv_btn_create(parent);
    lv_obj_t *read_limits_label = lv_label_create(settings_read_limits_btn);
    lv_label_set_text(read_limits_label, "Read Limits from VESC");
    lv_obj_align(read_limits_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_read_limits_btn, 20, y_pos);
    lv_obj_set_size(settings_read_limits_btn, SETTINGS_FULL_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_read_limits_btn, lv_color_hex(0x00a9ff), 0);
    lv_obj_set_style_text_color(settings_read_limits_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_read_limits_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_read_limits_btn, 8, 0);
    lv_obj_set_style_border_width(settings_read_limits_btn, 0, 0);
    lv_obj_add_event_cb(settings_read_limits_btn, read_limits_btn_event_cb, LV_EVENT_CLICKED, NULL);
    
    y_pos += 70;
    
    // Motor Current Max Spinbox
    settings_motor_current_label = lv_label_create(parent);
    lv_label_set_text(settings_motor_current_label, "Motor Current Max (A):");
    lv_obj_set_pos(settings_motor_current_label, 20, y_pos);
    lv_obj_set_style_text_color(settings_motor_current_label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_motor_current_label, UI_FONT_MENU, 0);
    
    // Minus button
    settings_motor_current_minus_btn = lv_btn_create(parent);
    lv_obj_t *motor_curr_minus_label = lv_label_create(settings_motor_current_minus_btn);
    lv_label_set_text(motor_curr_minus_label, "-");
    lv_obj_align(motor_curr_minus_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_motor_current_minus_btn, 20, y_pos + 30);
    lv_obj_set_size(settings_motor_current_minus_btn, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_motor_current_minus_btn, lv_color_hex(0xff4444), 0);
    lv_obj_set_style_text_color(settings_motor_current_minus_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_motor_current_minus_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_motor_current_minus_btn, 8, 0);
    lv_obj_set_style_border_width(settings_motor_current_minus_btn, 0, 0);
    lv_obj_add_event_cb(settings_motor_current_minus_btn, motor_current_minus_btn_event_cb, LV_EVENT_CLICKED, NULL);
    
    // Spinbox
    settings_motor_current_spinbox = lv_spinbox_create(parent);
    lv_spinbox_set_range(settings_motor_current_spinbox, 50, 2000); // 5.0 to 200.0 A
    lv_spinbox_set_digit_format(settings_motor_current_spinbox, 4, 3); // Format: "60.0"
    lv_spinbox_set_value(settings_motor_current_spinbox, 600); // Default 60.0A
    lv_spinbox_set_step(settings_motor_current_spinbox, 10); // 1.0 A steps
    lv_obj_set_pos(settings_motor_current_spinbox, 335, y_pos + 30);
    lv_obj_set_size(settings_motor_current_spinbox, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_motor_current_spinbox, lv_color_hex(0x1f1f1f), LV_PART_MAIN);
    lv_obj_set_style_text_color(settings_motor_current_spinbox, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_text_font(settings_motor_current_spinbox, UI_FONT_MENU, LV_PART_MAIN);
    lv_obj_set_style_border_width(settings_motor_current_spinbox, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(settings_motor_current_spinbox, lv_color_hex(0xff6600), LV_PART_MAIN);
    lv_obj_set_style_radius(settings_motor_current_spinbox, 8, LV_PART_MAIN);
    
    // Plus button
    settings_motor_current_plus_btn = lv_btn_create(parent);
    lv_obj_t *motor_curr_plus_label = lv_label_create(settings_motor_current_plus_btn);
    lv_label_set_text(motor_curr_plus_label, "+");
    lv_obj_align(motor_curr_plus_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_motor_current_plus_btn, 660, y_pos + 30);
    lv_obj_set_size(settings_motor_current_plus_btn, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_motor_current_plus_btn, lv_color_hex(0x00a9ff), 0);
    lv_obj_set_style_text_color(settings_motor_current_plus_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_motor_current_plus_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_motor_current_plus_btn, 8, 0);
    lv_obj_set_style_border_width(settings_motor_current_plus_btn, 0, 0);
    lv_obj_add_event_cb(settings_motor_current_plus_btn, motor_current_plus_btn_event_cb, LV_EVENT_CLICKED, NULL);
    
    y_pos += spacing;
    
    // Battery Current Max Spinbox
    settings_battery_current_label = lv_label_create(parent);
    lv_label_set_text(settings_battery_current_label, "Battery Current Max (A):");
    lv_obj_set_pos(settings_battery_current_label, 20, y_pos);
    lv_obj_set_style_text_color(settings_battery_current_label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_battery_current_label, UI_FONT_MENU, 0);
    
    // Minus button
    settings_battery_current_minus_btn = lv_btn_create(parent);
    lv_obj_t *batt_curr_minus_label = lv_label_create(settings_battery_current_minus_btn);
    lv_label_set_text(batt_curr_minus_label, "-");
    lv_obj_align(batt_curr_minus_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_battery_current_minus_btn, 20, y_pos + 30);
    lv_obj_set_size(settings_battery_current_minus_btn, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_battery_current_minus_btn, lv_color_hex(0xff4444), 0);
    lv_obj_set_style_text_color(settings_battery_current_minus_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_battery_current_minus_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_battery_current_minus_btn, 8, 0);
    lv_obj_set_style_border_width(settings_battery_current_minus_btn, 0, 0);
    lv_obj_add_event_cb(settings_battery_current_minus_btn, battery_current_minus_btn_event_cb, LV_EVENT_CLICKED, NULL);
    
    // Spinbox
    settings_battery_current_spinbox = lv_spinbox_create(parent);
    lv_spinbox_set_range(settings_battery_current_spinbox, 50, 2000); // 5.0 to 200.0 A
    lv_spinbox_set_digit_format(settings_battery_current_spinbox, 4, 3); // Format: "45.0"
    lv_spinbox_set_value(settings_battery_current_spinbox, 450); // Default 45.0A
    lv_spinbox_set_step(settings_battery_current_spinbox, 10); // 1.0 A steps
    lv_obj_set_pos(settings_battery_current_spinbox, 335, y_pos + 30);
    lv_obj_set_size(settings_battery_current_spinbox, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_battery_current_spinbox, lv_color_hex(0x1f1f1f), LV_PART_MAIN);
    lv_obj_set_style_text_color(settings_battery_current_spinbox, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_text_font(settings_battery_current_spinbox, UI_FONT_MENU, LV_PART_MAIN);
    lv_obj_set_style_border_width(settings_battery_current_spinbox, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(settings_battery_current_spinbox, lv_color_hex(0xffaa00), LV_PART_MAIN);
    lv_obj_set_style_radius(settings_battery_current_spinbox, 8, LV_PART_MAIN);
    
    // Plus button
    settings_battery_current_plus_btn = lv_btn_create(parent);
    lv_obj_t *batt_curr_plus_label = lv_label_create(settings_battery_current_plus_btn);
    lv_label_set_text(batt_curr_plus_label, "+");
    lv_obj_align(batt_curr_plus_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_battery_current_plus_btn, 660, y_pos + 30);
    lv_obj_set_size(settings_battery_current_plus_btn, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_battery_current_plus_btn, lv_color_hex(0x00a9ff), 0);
    lv_obj_set_style_text_color(settings_battery_current_plus_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_battery_current_plus_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_battery_current_plus_btn, 8, 0);
    lv_obj_set_style_border_width(settings_battery_current_plus_btn, 0, 0);
    lv_obj_add_event_cb(settings_battery_current_plus_btn, battery_current_plus_btn_event_cb, LV_EVENT_CLICKED, NULL);
    
    y_pos += spacing;
    
    // ERPM Max Spinbox
    settings_erpm_max_label = lv_label_create(parent);
    lv_label_set_text(settings_erpm_max_label, "ERPM Max (x1000):");
    lv_obj_set_pos(settings_erpm_max_label, 20, y_pos);
    lv_obj_set_style_text_color(settings_erpm_max_label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_erpm_max_label, UI_FONT_MENU, 0);
    
    // Minus button
    settings_erpm_max_minus_btn = lv_btn_create(parent);
    lv_obj_t *erpm_minus_label = lv_label_create(settings_erpm_max_minus_btn);
    lv_label_set_text(erpm_minus_label, "-");
    lv_obj_align(erpm_minus_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_erpm_max_minus_btn, 20, y_pos + 30);
    lv_obj_set_size(settings_erpm_max_minus_btn, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_erpm_max_minus_btn, lv_color_hex(0xff4444), 0);
    lv_obj_set_style_text_color(settings_erpm_max_minus_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_erpm_max_minus_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_erpm_max_minus_btn, 8, 0);
    lv_obj_set_style_border_width(settings_erpm_max_minus_btn, 0, 0);
    lv_obj_add_event_cb(settings_erpm_max_minus_btn, erpm_max_minus_btn_event_cb, LV_EVENT_CLICKED, NULL);
    
    // Spinbox  
    settings_erpm_max_spinbox = lv_spinbox_create(parent);
    lv_spinbox_set_range(settings_erpm_max_spinbox, 10, 200); // 10k to 200k ERPM
    lv_spinbox_set_digit_format(settings_erpm_max_spinbox, 3, 0); // Format: "60" (means 60k)
    lv_spinbox_set_value(settings_erpm_max_spinbox, 60); // Default 60k ERPM
    lv_spinbox_set_step(settings_erpm_max_spinbox, 5); // 5k ERPM steps
    lv_obj_set_pos(settings_erpm_max_spinbox, 335, y_pos + 30);
    lv_obj_set_size(settings_erpm_max_spinbox, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_erpm_max_spinbox, lv_color_hex(0x1f1f1f), LV_PART_MAIN);
    lv_obj_set_style_text_color(settings_erpm_max_spinbox, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_text_font(settings_erpm_max_spinbox, UI_FONT_MENU, LV_PART_MAIN);
    lv_obj_set_style_border_width(settings_erpm_max_spinbox, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(settings_erpm_max_spinbox, lv_color_hex(0x00ff00), LV_PART_MAIN);
    lv_obj_set_style_radius(settings_erpm_max_spinbox, 8, LV_PART_MAIN);
    
    // Plus button
    settings_erpm_max_plus_btn = lv_btn_create(parent);
    lv_obj_t *erpm_plus_label = lv_label_create(settings_erpm_max_plus_btn);
    lv_label_set_text(erpm_plus_label, "+");
    lv_obj_align(erpm_plus_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_erpm_max_plus_btn, 660, y_pos + 30);
    lv_obj_set_size(settings_erpm_max_plus_btn, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_erpm_max_plus_btn, lv_color_hex(0x00a9ff), 0);
    lv_obj_set_style_text_color(settings_erpm_max_plus_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_erpm_max_plus_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_erpm_max_plus_btn, 8, 0);
    lv_obj_set_style_border_width(settings_erpm_max_plus_btn, 0, 0);
    lv_obj_add_event_cb(settings_erpm_max_plus_btn, erpm_max_plus_btn_event_cb, LV_EVENT_CLICKED, NULL);
    
    y_pos += spacing;
    
    // Apply Limits Button
    settings_apply_limits_btn = lv_btn_create(parent);
    lv_obj_t *apply_limits_label = lv_label_create(settings_apply_limits_btn);
    lv_label_set_text(apply_limits_label, "Apply Limits to VESC");
    lv_obj_align(apply_limits_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_apply_limits_btn, 20, y_pos);
    lv_obj_set_size(settings_apply_limits_btn, SETTINGS_FULL_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_apply_limits_btn, lv_color_hex(0xff6600), 0);
    lv_obj_set_style_text_color(settings_apply_limits_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_apply_limits_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_apply_limits_btn, 8, 0);
    lv_obj_set_style_border_width(settings_apply_limits_btn, 0, 0);
    lv_obj_add_event_cb(settings_apply_limits_btn, apply_limits_btn_event_cb, LV_EVENT_CLICKED, NULL);
    
    y_pos += 70;
    
    // Limits Status Label
    settings_limits_status_label = lv_label_create(parent);
    lv_label_set_text(settings_limits_status_label, "Press 'Read Limits' to load VESC values");
    lv_obj_set_pos(settings_limits_status_label, 20, y_pos);
    lv_obj_set_style_text_color(settings_limits_status_label, lv_color_hex(0xaaaaaa), 0);
    lv_obj_set_style_text_font(settings_limits_status_label, UI_FONT_MENU, 0);
    
    y_pos += spacing;
    */
    /*
    // ========== Brightness Slider ==========
    settings_brightness_label = lv_label_create(parent);
    sprintf(buf, "Brightness: %d%%", brightness);
    lv_label_set_text(settings_brightness_label, buf);
    lv_obj_set_pos(settings_brightness_label, 20, y_pos);
    lv_obj_set_style_text_color(settings_brightness_label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_brightness_label, UI_FONT_MENU, 0);
    
    settings_brightness_slider = lv_slider_create(parent);
    lv_slider_set_range(settings_brightness_slider, 10, 100);
    lv_slider_set_value(settings_brightness_slider, brightness, LV_ANIM_OFF);
    lv_obj_set_pos(settings_brightness_slider, 20, y_pos + 35);
    lv_obj_set_size(settings_brightness_slider, SETTINGS_FULL_W, 20); // Slightly thicker for better touch
    lv_obj_set_style_bg_color(settings_brightness_slider, lv_color_hex(0x2a3440), LV_PART_MAIN);
    lv_obj_set_style_bg_color(settings_brightness_slider, lv_color_hex(0xffa500), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(settings_brightness_slider, lv_color_hex(0xffffff), LV_PART_KNOB);
    lv_obj_set_style_radius(settings_brightness_slider, 10, LV_PART_MAIN); // Rounded slider
    lv_obj_set_style_radius(settings_brightness_slider, 10, LV_PART_INDICATOR);
    lv_obj_add_event_cb(settings_brightness_slider, brightness_slider_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
    
    y_pos += spacing;
    */
    SETTINGS_GROUP(SETTINGS_TAB_DISPLAY);
    // ========== Brightness Gesture Switch ==========
    settings_brightness_gesture_label =
        settings_heading_create(parent, y_pos, "Brightness gesture");

    settings_brightness_gesture_switch = lv_switch_create(parent);
    lv_obj_set_pos(settings_brightness_gesture_switch, SETTINGS_SWITCH_X, y_pos + 15);
    lv_obj_set_size(settings_brightness_gesture_switch, SETTINGS_SW_W, SETTINGS_SW_H);
    if (settings_wrapper_get_brightness_gesture_enabled()) {
        lv_obj_add_state(settings_brightness_gesture_switch, LV_STATE_CHECKED);
    }
    lv_obj_set_style_bg_color(settings_brightness_gesture_switch, lv_color_hex(0x2a3440), LV_PART_MAIN);
    lv_obj_set_style_bg_color(settings_brightness_gesture_switch, lv_color_hex(0x00a9ff), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(settings_brightness_gesture_switch, brightness_gesture_switch_event_cb, LV_EVENT_VALUE_CHANGED, NULL);

    y_pos += SETTINGS_ROW_H;

    // ========== Music Widget Switch ==========
    settings_music_widget_label =
        settings_heading_create(parent, y_pos, "Music widget");

    settings_music_widget_switch = lv_switch_create(parent);
    lv_obj_set_pos(settings_music_widget_switch, SETTINGS_SWITCH_X, y_pos + 15);
    lv_obj_set_size(settings_music_widget_switch, SETTINGS_SW_W, SETTINGS_SW_H);
    if (settings_wrapper_get_music_widget_enabled()) {
        lv_obj_add_state(settings_music_widget_switch, LV_STATE_CHECKED);
    }
    lv_obj_set_style_bg_color(settings_music_widget_switch, lv_color_hex(0x2a3440), LV_PART_MAIN);
    lv_obj_set_style_bg_color(settings_music_widget_switch, lv_color_hex(0x00a9ff), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(settings_music_widget_switch, music_widget_switch_event_cb, LV_EVENT_VALUE_CHANGED, NULL);

    y_pos += SETTINGS_ROW_H;

    // ========== Music Buttons Switch ==========
    settings_music_buttons_label =
        settings_heading_create(parent, y_pos, "Music buttons");

    settings_music_buttons_switch = lv_switch_create(parent);
    lv_obj_set_pos(settings_music_buttons_switch, SETTINGS_SWITCH_X, y_pos + 15);
    lv_obj_set_size(settings_music_buttons_switch, SETTINGS_SW_W, SETTINGS_SW_H);
    if (settings_wrapper_get_music_buttons_enabled()) {
        lv_obj_add_state(settings_music_buttons_switch, LV_STATE_CHECKED);
    }
    lv_obj_set_style_bg_color(settings_music_buttons_switch, lv_color_hex(0x2a3440), LV_PART_MAIN);
    lv_obj_set_style_bg_color(settings_music_buttons_switch, lv_color_hex(0x00a9ff), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(settings_music_buttons_switch, music_buttons_switch_event_cb, LV_EVENT_VALUE_CHANGED, NULL);

    y_pos += SETTINGS_ROW_H;

    SETTINGS_GROUP(SETTINGS_TAB_SYSTEM);

#if defined(TF811_PORT)
    {
        settings_heading_create(parent, y_pos, "Touchscreen test");
        lv_obj_t *btn=lv_btn_create(parent);
        lv_obj_set_pos(btn, SETTINGS_OPEN_X, y_pos + 8);
        lv_obj_set_size(btn, SETTINGS_OPEN_W, 44);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x0076bc), 0);
        lv_obj_set_style_radius(btn, 8, 0);
        lv_obj_t *label=lv_label_create(btn);
        lv_label_set_text(label, "Test");
        lv_obj_center(label);
        lv_obj_add_event_cb(btn,tt_open,LV_EVENT_CLICKED,NULL);
    }
    y_pos += SETTINGS_ROW_H;
#endif

#if defined(TF811_PORT)
    if (pal_nor_from_sd()) {
        settings_heading_create(parent, y_pos, "Internal NOR flash");
        lv_obj_t *btn=lv_btn_create(parent);
        lv_obj_set_pos(btn, SETTINGS_OPEN_X, y_pos + 8);
        lv_obj_set_size(btn, SETTINGS_OPEN_W, 44);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x00a9ff), 0);
        lv_obj_set_style_radius(btn, 8, 0);
        lv_obj_t *label=lv_label_create(btn);
        lv_label_set_text(label, "Install to NOR");
        lv_obj_center(label);
        lv_obj_add_event_cb(btn,nor_open,LV_EVENT_CLICKED,NULL);
        y_pos += SETTINGS_ROW_H;
    }
#endif

    settings_show_fps_label = settings_heading_create(parent, y_pos, "Debug overlay (FPS/RAM)");
    settings_show_fps_switch = lv_switch_create(parent);
    lv_obj_set_pos(settings_show_fps_switch, SETTINGS_SWITCH_X, y_pos + 15);
    lv_obj_set_size(settings_show_fps_switch, SETTINGS_SW_W, SETTINGS_SW_H);
    if (settings_wrapper_get_show_fps()) lv_obj_add_state(settings_show_fps_switch, LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(settings_show_fps_switch, lv_color_hex(0x2a3440), LV_PART_MAIN);
    lv_obj_set_style_bg_color(settings_show_fps_switch, lv_color_hex(0x00a9ff), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(settings_show_fps_switch, show_fps_switch_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
    y_pos += SETTINGS_ROW_H;

    // ========== Demo Mode Switch ==========
    settings_demo_mode_label = settings_heading_create(parent, y_pos, "Demo mode");

    settings_demo_mode_switch = lv_switch_create(parent);
    lv_obj_set_pos(settings_demo_mode_switch, SETTINGS_SWITCH_X, y_pos + 15);
    lv_obj_set_size(settings_demo_mode_switch, SETTINGS_SW_W, SETTINGS_SW_H);
    if (dashboard_demo_is_active()) {
        lv_obj_add_state(settings_demo_mode_switch, LV_STATE_CHECKED);
    }
    lv_obj_set_style_bg_color(settings_demo_mode_switch, lv_color_hex(0x2a3440), LV_PART_MAIN);
    lv_obj_set_style_bg_color(settings_demo_mode_switch, lv_color_hex(0x00a9ff), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(settings_demo_mode_switch, demo_mode_switch_event_cb, LV_EVENT_VALUE_CHANGED, NULL);

    y_pos += SETTINGS_ROW_H;

    // ========== VESC Emulator Switch ==========
    settings_vesc_emulator_label = settings_heading_create(parent, y_pos, "VESC Emulator");

    settings_vesc_emulator_switch = lv_switch_create(parent);
    lv_obj_set_pos(settings_vesc_emulator_switch, SETTINGS_SWITCH_X, y_pos + 15);
    lv_obj_set_size(settings_vesc_emulator_switch, SETTINGS_SW_W, SETTINGS_SW_H);
    if (settings_wrapper_get_vesc_emulator()) {
        lv_obj_add_state(settings_vesc_emulator_switch, LV_STATE_CHECKED);
    }
    lv_obj_set_style_bg_color(settings_vesc_emulator_switch, lv_color_hex(0x2a3440), LV_PART_MAIN);
    lv_obj_set_style_bg_color(settings_vesc_emulator_switch, lv_color_hex(0x00a9ff),
                              LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(settings_vesc_emulator_switch, vesc_emulator_switch_event_cb,
                        LV_EVENT_VALUE_CHANGED, NULL);

    settings_vesc_emulator_hint = lv_label_create(parent);
    lv_label_set_text(settings_vesc_emulator_hint, "Restart required");
    settings_hint_place(settings_vesc_emulator_hint, 220, y_pos + 22);
    lv_obj_set_style_text_color(settings_vesc_emulator_hint, lv_color_hex(0x999999), 0);
    lv_obj_set_style_text_font(settings_vesc_emulator_hint, &lv_font_Orbitron_SemiBold_12, 0);

    y_pos += SETTINGS_ROW_H;

#ifdef LV_REALDEVICE
    // ========== Previous firmware (the other OTA slot) ==========
    {
        char prev[FW_INFO_MAX + 8];
        char caption[64];
        bool have = fw_slots_other_label(prev, sizeof prev);
        if (have) snprintf(caption, sizeof caption, "Previous firmware: %s", prev);
        else      snprintf(caption, sizeof caption, "Previous firmware: none yet");
        settings_heading_create(parent, y_pos, caption);

        if (have) {
            lv_obj_t *b = lv_btn_create(parent);
            lv_obj_set_pos(b, SETTINGS_OPEN_X, y_pos + 8);
            lv_obj_set_size(b, SETTINGS_OPEN_W, 44);
            lv_obj_set_style_bg_color(b, lv_color_hex(0xffa500), 0);
            lv_obj_set_style_radius(b, 8, 0);
            s_fw_slot_lbl = lv_label_create(b);
            lv_label_set_text(s_fw_slot_lbl, "Switch");
            lv_obj_center(s_fw_slot_lbl);
            s_fw_slot_armed = false;
            lv_obj_add_event_cb(b, fw_slot_btn_event_cb, LV_EVENT_CLICKED, NULL);
            lv_obj_add_event_cb(b, fw_slot_deleted_cb, LV_EVENT_DELETE, NULL);
        }
    }
    y_pos += SETTINGS_ROW_H;
#endif /* LV_REALDEVICE */

#if UI_HAS_ANDROID_AUTO
    SETTINGS_GROUP(SETTINGS_TAB_CONNECTION);

    // ========== AA Auto-Connect Switch ==========
    // Controls the BT agent's auto-reconnect-on-boot loop (it HFP-pages the
    // last paired phone until ACL comes up). When off, the agent stays quiet
    // and the user must initiate BT from the phone side.
    settings_aa_autoconnect_label =
        settings_heading_create(parent, y_pos, "AA Auto-Connect");

    settings_aa_autoconnect_switch = lv_switch_create(parent);
    lv_obj_set_pos(settings_aa_autoconnect_switch, SETTINGS_SWITCH_X, y_pos + 15);
    lv_obj_set_size(settings_aa_autoconnect_switch, SETTINGS_SW_W, SETTINGS_SW_H);
    if (settings_wrapper_get_aa_autoconnect()) {
        lv_obj_add_state(settings_aa_autoconnect_switch, LV_STATE_CHECKED);
    }
    lv_obj_set_style_bg_color(settings_aa_autoconnect_switch, lv_color_hex(0x2a3440), LV_PART_MAIN);
    lv_obj_set_style_bg_color(settings_aa_autoconnect_switch, lv_color_hex(0x00a9ff),
                              LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(settings_aa_autoconnect_switch, aa_autoconnect_switch_event_cb,
                        LV_EVENT_VALUE_CHANGED, NULL);

    settings_aa_autoconnect_hint = lv_label_create(parent);
    lv_label_set_text(settings_aa_autoconnect_hint, "Reconnect to last phone on power-on");
    settings_hint_place(settings_aa_autoconnect_hint, 250, y_pos + 22);
    lv_obj_set_style_text_color(settings_aa_autoconnect_hint, lv_color_hex(0x999999), 0);
    lv_obj_set_style_text_font(settings_aa_autoconnect_hint, &lv_font_Orbitron_SemiBold_12, 0);

    y_pos += SETTINGS_ROW_H;
#endif /* UI_HAS_ANDROID_AUTO */

    SETTINGS_GROUP(SETTINGS_TAB_DISPLAY);

    // ========== Units Switch ==========
    // OFF = metric (km, km/h), ON = imperial (miles, mph). Applies live across
    // the dashboard, AA HUD overlay and trip statistics.
    settings_units_label = settings_heading_create(parent, y_pos, "Units (miles)");

    settings_units_switch = lv_switch_create(parent);
    lv_obj_set_pos(settings_units_switch, SETTINGS_SWITCH_X, y_pos + 15);
    lv_obj_set_size(settings_units_switch, SETTINGS_SW_W, SETTINGS_SW_H);
    if (settings_wrapper_get_use_imperial()) {
        lv_obj_add_state(settings_units_switch, LV_STATE_CHECKED);
    }
    lv_obj_set_style_bg_color(settings_units_switch, lv_color_hex(0x2a3440), LV_PART_MAIN);
    lv_obj_set_style_bg_color(settings_units_switch, lv_color_hex(0x00a9ff),
                              LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(settings_units_switch, units_switch_event_cb,
                        LV_EVENT_VALUE_CHANGED, NULL);

    settings_units_hint = lv_label_create(parent);
    lv_label_set_text(settings_units_hint, "Off = km / km/h, On = miles / mph");
    settings_hint_place(settings_units_hint, 230, y_pos + 22);
    lv_obj_set_style_text_color(settings_units_hint, lv_color_hex(0x999999), 0);
    lv_obj_set_style_text_font(settings_units_hint, &lv_font_Orbitron_SemiBold_12, 0);

    y_pos += SETTINGS_ROW_H;

    // ========== Temperature Units Switch ==========
    // OFF = Celsius, ON = Fahrenheit. Applies live to the dashboard motor /
    // controller temperatures and the trip-statistics temperature chart.
    settings_temp_unit_label = settings_heading_create(parent, y_pos, "Temperature (F)");

    settings_temp_unit_switch = lv_switch_create(parent);
    lv_obj_set_pos(settings_temp_unit_switch, SETTINGS_SWITCH_X, y_pos + 15);
    lv_obj_set_size(settings_temp_unit_switch, SETTINGS_SW_W, SETTINGS_SW_H);
    if (settings_wrapper_get_use_fahrenheit()) {
        lv_obj_add_state(settings_temp_unit_switch, LV_STATE_CHECKED);
    }
    lv_obj_set_style_bg_color(settings_temp_unit_switch, lv_color_hex(0x2a3440), LV_PART_MAIN);
    lv_obj_set_style_bg_color(settings_temp_unit_switch, lv_color_hex(0x00a9ff),
                              LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(settings_temp_unit_switch, temp_unit_switch_event_cb,
                        LV_EVENT_VALUE_CHANGED, NULL);

    settings_temp_unit_hint = lv_label_create(parent);
    lv_label_set_text(settings_temp_unit_hint, "Off = Celsius, On = Fahrenheit");
    settings_hint_place(settings_temp_unit_hint, 230, y_pos + 22);
    lv_obj_set_style_text_color(settings_temp_unit_hint, lv_color_hex(0x999999), 0);
    lv_obj_set_style_text_font(settings_temp_unit_hint, &lv_font_Orbitron_SemiBold_12, 0);

    y_pos += SETTINGS_ROW_H;

    SETTINGS_GROUP(SETTINGS_TAB_BIKE);

    // ========== Pedal Assist (PAS) ==========
    // Opens the dedicated on-device PAS screen (sensor pairing, live cadence,
    // assist tuning). The head unit owns the whole feature РІР‚вЂќ no phone.
    settings_heading_create(parent, y_pos, "Pedal assist (PAS)");
    {
        lv_obj_t *pas_btn = lv_btn_create(parent);
        lv_obj_set_pos(pas_btn, SETTINGS_OPEN_X, y_pos + 8);
        lv_obj_set_size(pas_btn, SETTINGS_OPEN_W, 44);
        lv_obj_set_style_bg_color(pas_btn, lv_color_hex(0x00a9ff), 0);
        lv_obj_set_style_radius(pas_btn, 8, 0);
        lv_obj_t *pas_lbl = lv_label_create(pas_btn);
        lv_label_set_text(pas_lbl, "Open");
        lv_obj_center(pas_lbl);
        lv_obj_add_event_cb(pas_btn, pas_open_btn_event_cb, LV_EVENT_CLICKED, NULL);
    }
    y_pos += SETTINGS_ROW_H;

    // ========== Wheel-speed sensor ==========
    // Opens the dedicated speed-sensor screen (source selector, CSC sensor
    // pairing, wheel diameter, live speed/trip/odometer). The speed source,
    // sensor binding and odometer live in the "spdsns" NVS namespace and
    // deliberately survive the settings Reset button (PAS precedent; the
    // odometer must never be resettable). wheel_mm is reset there already.
    settings_heading_create(parent, y_pos, "Speed sensor");
    {
        lv_obj_t *spd_btn = lv_btn_create(parent);
        lv_obj_set_pos(spd_btn, SETTINGS_OPEN_X, y_pos + 8);
        lv_obj_set_size(spd_btn, SETTINGS_OPEN_W, 44);
        lv_obj_set_style_bg_color(spd_btn, lv_color_hex(0x00a9ff), 0);
        lv_obj_set_style_radius(spd_btn, 8, 0);
        lv_obj_t *spd_lbl = lv_label_create(spd_btn);
        lv_label_set_text(spd_lbl, "Open");
        lv_obj_center(spd_lbl);
        lv_obj_add_event_cb(spd_btn, speed_open_btn_event_cb, LV_EVENT_CLICKED, NULL);
    }
    y_pos += SETTINGS_ROW_H;

    // ========== Odometer (lifetime total, editable) =====================
    // Kept on this display (components/dev_settings/vesc_odo_persist.c) and
    // checkpointed into the raw trip log every ~10 s: the controller only
    // flushes its own counter occasionally, so a key-off right after a ride
    // used to lose the tail. "Set" opens a modal with a number keyboard.
    {
        char cap[48];
        odo_settings_summary(cap, (int)sizeof cap);
        settings_odometer_label = settings_heading_create(parent, y_pos, cap);

        lv_obj_t *odo_btn = lv_btn_create(parent);
        lv_obj_set_pos(odo_btn, SETTINGS_OPEN_X, y_pos + 8);
        lv_obj_set_size(odo_btn, SETTINGS_OPEN_W, 44);
        lv_obj_set_style_bg_color(odo_btn, lv_color_hex(0x00a9ff), 0);
        lv_obj_set_style_radius(odo_btn, 8, 0);
        lv_obj_t *odo_lbl = lv_label_create(odo_btn);
        lv_label_set_text(odo_lbl, "Set");
        lv_obj_center(odo_lbl);
        lv_obj_add_event_cb(odo_btn, odo_set_btn_event_cb, LV_EVENT_CLICKED, NULL);

        lv_obj_t *odo_hint = lv_label_create(parent);
        lv_label_set_text(odo_hint, "Saved here every 10 s - a power cut keeps the last ride");
        lv_label_set_long_mode(odo_hint, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(odo_hint, SETTINGS_MARGIN, y_pos + 54);
        lv_obj_set_width(odo_hint, SETTINGS_FULL_W);
        lv_obj_set_style_text_color(odo_hint, lv_color_hex(0x999999), 0);
        lv_obj_set_style_text_font(odo_hint, &lv_font_Orbitron_SemiBold_12, 0);
    }
    y_pos += SETTINGS_ROW_H + 18;

    /*
    // ========== Wheel Diameter Spinbox ==========
    uint16_t wheel_diameter = settings_wrapper_get_wheel_diameter_mm();
    
    settings_wheel_diameter_label = lv_label_create(parent);
    lv_label_set_text(settings_wheel_diameter_label, "Wheel Diameter (mm):");
    lv_obj_set_pos(settings_wheel_diameter_label, 20, y_pos);
    lv_obj_set_style_text_color(settings_wheel_diameter_label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_wheel_diameter_label, UI_FONT_MENU, 0);
    
    // Minus button
    settings_wheel_diameter_minus_btn = lv_btn_create(parent);
    lv_obj_t *wheel_diam_minus_label = lv_label_create(settings_wheel_diameter_minus_btn);
    lv_label_set_text(wheel_diam_minus_label, "-");
    lv_obj_align(wheel_diam_minus_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_wheel_diameter_minus_btn, 20, y_pos + 30);
    lv_obj_set_size(settings_wheel_diameter_minus_btn, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_wheel_diameter_minus_btn, lv_color_hex(0xff4444), 0);
    lv_obj_set_style_text_color(settings_wheel_diameter_minus_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_wheel_diameter_minus_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_wheel_diameter_minus_btn, 8, 0);
    lv_obj_set_style_border_width(settings_wheel_diameter_minus_btn, 0, 0);
    lv_obj_add_event_cb(settings_wheel_diameter_minus_btn, wheel_diameter_minus_btn_event_cb, LV_EVENT_CLICKED, NULL);
    
    // Spinbox
    settings_wheel_diameter_spinbox = lv_spinbox_create(parent);
    lv_spinbox_set_range(settings_wheel_diameter_spinbox, 0, 2000);
    lv_spinbox_set_digit_format(settings_wheel_diameter_spinbox, 3, 0); // 3 digits, 0 decimal places
    lv_spinbox_set_value(settings_wheel_diameter_spinbox, wheel_diameter);
    lv_spinbox_set_step(settings_wheel_diameter_spinbox, 5); // 5mm increments
    lv_obj_set_pos(settings_wheel_diameter_spinbox, 335, y_pos + 30);
    lv_obj_set_size(settings_wheel_diameter_spinbox, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    
    // Style the spinbox
    lv_obj_set_style_bg_color(settings_wheel_diameter_spinbox, lv_color_hex(0x1f1f1f), LV_PART_MAIN);
    lv_obj_set_style_text_color(settings_wheel_diameter_spinbox, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_text_font(settings_wheel_diameter_spinbox, UI_FONT_MENU, LV_PART_MAIN);
    lv_obj_set_style_border_width(settings_wheel_diameter_spinbox, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(settings_wheel_diameter_spinbox, lv_color_hex(0x00a9ff), LV_PART_MAIN);
    lv_obj_set_style_radius(settings_wheel_diameter_spinbox, 8, LV_PART_MAIN);
    
    lv_obj_add_event_cb(settings_wheel_diameter_spinbox, wheel_diameter_spinbox_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
    
    // Plus button
    settings_wheel_diameter_plus_btn = lv_btn_create(parent);
    lv_obj_t *wheel_diam_plus_label = lv_label_create(settings_wheel_diameter_plus_btn);
    lv_label_set_text(wheel_diam_plus_label, "+");
    lv_obj_align(wheel_diam_plus_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_wheel_diameter_plus_btn, 660, y_pos + 30);
    lv_obj_set_size(settings_wheel_diameter_plus_btn, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_wheel_diameter_plus_btn, lv_color_hex(0x00a9ff), 0);
    lv_obj_set_style_text_color(settings_wheel_diameter_plus_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_wheel_diameter_plus_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_wheel_diameter_plus_btn, 8, 0);
    lv_obj_set_style_border_width(settings_wheel_diameter_plus_btn, 0, 0);
    lv_obj_add_event_cb(settings_wheel_diameter_plus_btn, wheel_diameter_plus_btn_event_cb, LV_EVENT_CLICKED, NULL);

    y_pos += spacing;

    // ========== Motor Poles Spinbox ==========
    uint8_t motor_poles = settings_wrapper_get_motor_poles();

    settings_motor_poles_label = lv_label_create(parent);
    lv_label_set_text(settings_motor_poles_label, "Motor Poles:");
    lv_obj_set_pos(settings_motor_poles_label, 20, y_pos);
    lv_obj_set_style_text_color(settings_motor_poles_label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_motor_poles_label, UI_FONT_MENU, 0);

    // Minus button
    settings_motor_poles_minus_btn = lv_btn_create(parent);
    lv_obj_t *motor_poles_minus_label = lv_label_create(settings_motor_poles_minus_btn);
    lv_label_set_text(motor_poles_minus_label, "-");
    lv_obj_align(motor_poles_minus_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_motor_poles_minus_btn, 20, y_pos + 30);
    lv_obj_set_size(settings_motor_poles_minus_btn, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_motor_poles_minus_btn, lv_color_hex(0xff4444), 0);
    lv_obj_set_style_text_color(settings_motor_poles_minus_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_motor_poles_minus_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_motor_poles_minus_btn, 8, 0);
    lv_obj_set_style_border_width(settings_motor_poles_minus_btn, 0, 0);
    lv_obj_add_event_cb(settings_motor_poles_minus_btn, motor_poles_minus_btn_event_cb, LV_EVENT_CLICKED, NULL);

    // Spinbox
    settings_motor_poles_spinbox = lv_spinbox_create(parent);
    lv_spinbox_set_range(settings_motor_poles_spinbox, 0, 50);
    lv_spinbox_set_digit_format(settings_motor_poles_spinbox, 2, 0); // 2 digits, 0 decimal places
    lv_spinbox_set_value(settings_motor_poles_spinbox, motor_poles);
    lv_spinbox_set_step(settings_motor_poles_spinbox, 1);
    lv_obj_set_pos(settings_motor_poles_spinbox, 335, y_pos + 30);
    lv_obj_set_size(settings_motor_poles_spinbox, SETTINGS_STEP_W, SETTINGS_CTRL_H);

    // Style the spinbox
    lv_obj_set_style_bg_color(settings_motor_poles_spinbox, lv_color_hex(0x1f1f1f), LV_PART_MAIN);
    lv_obj_set_style_text_color(settings_motor_poles_spinbox, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_text_font(settings_motor_poles_spinbox, UI_FONT_MENU, LV_PART_MAIN);
    lv_obj_set_style_border_width(settings_motor_poles_spinbox, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(settings_motor_poles_spinbox, lv_color_hex(0x00a9ff), LV_PART_MAIN);
    lv_obj_set_style_radius(settings_motor_poles_spinbox, 8, LV_PART_MAIN);

    lv_obj_add_event_cb(settings_motor_poles_spinbox, motor_poles_spinbox_event_cb, LV_EVENT_VALUE_CHANGED, NULL);

    // Plus button
    settings_motor_poles_plus_btn = lv_btn_create(parent);
    lv_obj_t *motor_poles_plus_label = lv_label_create(settings_motor_poles_plus_btn);
    lv_label_set_text(motor_poles_plus_label, "+");
    lv_obj_align(motor_poles_plus_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_motor_poles_plus_btn, 660, y_pos + 30);
    lv_obj_set_size(settings_motor_poles_plus_btn, SETTINGS_STEP_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_motor_poles_plus_btn, lv_color_hex(0x00a9ff), 0);
    lv_obj_set_style_text_color(settings_motor_poles_plus_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_motor_poles_plus_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_motor_poles_plus_btn, 8, 0);
    lv_obj_set_style_border_width(settings_motor_poles_plus_btn, 0, 0);
    lv_obj_add_event_cb(settings_motor_poles_plus_btn, motor_poles_plus_btn_event_cb, LV_EVENT_CLICKED, NULL);

    y_pos += spacing;
*/
    SETTINGS_GROUP(SETTINGS_TAB_SYSTEM);

    // ========== System actions ========================================
    // Files and QR codes separate the manual trip reset from Reset all.
    y_pos += 10;

    settings_reset_trip_button = lv_btn_create(parent);
    lv_obj_t *reset_trip_label = lv_label_create(settings_reset_trip_button);
    lv_label_set_text(reset_trip_label, "Reset trip");
    lv_obj_align(reset_trip_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_reset_trip_button, SETTINGS_ACTION_X(0), y_pos);
    lv_obj_set_size(settings_reset_trip_button, SETTINGS_ACTION_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_reset_trip_button, lv_color_hex(0xff8800), 0);
    lv_obj_set_style_text_color(settings_reset_trip_button, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_reset_trip_button, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_reset_trip_button, 8, 0);
    lv_obj_set_style_border_width(settings_reset_trip_button, 0, 0);
    lv_obj_add_event_cb(settings_reset_trip_button, reset_trip_button_event_cb,
                        LV_EVENT_CLICKED, NULL);

    // ========== Files browser (same row as Reset trip, second slot) =====
    lv_obj_t *files_btn = lv_btn_create(parent);
    lv_obj_t *files_lbl = lv_label_create(files_btn);
    lv_label_set_text(files_lbl, "Files");
    lv_obj_align(files_lbl, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(files_btn, SETTINGS_ACTION_X(1), y_pos);
    lv_obj_set_size(files_btn, SETTINGS_ACTION_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(files_btn, lv_color_hex(0x2a3440), 0);
    lv_obj_set_style_text_color(files_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(files_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(files_btn, 8, 0);
    lv_obj_set_style_border_width(files_btn, 0, 0);
    lv_obj_add_event_cb(files_btn, settings_files_button_event_cb,
                        LV_EVENT_CLICKED, NULL);

    lv_obj_t *qr_btn = lv_btn_create(parent);
    lv_obj_t *qr_lbl = lv_label_create(qr_btn);
    lv_label_set_text(qr_lbl, "QR codes");
    lv_obj_align(qr_lbl, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(qr_btn, SETTINGS_ACTION_X(2), y_pos);
    lv_obj_set_size(qr_btn, SETTINGS_ACTION_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(qr_btn, lv_color_hex(0x2a3440), 0);
    lv_obj_set_style_text_color(qr_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(qr_btn, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(qr_btn, 8, 0);
    lv_obj_set_style_border_width(qr_btn, 0, 0);
    lv_obj_add_event_cb(qr_btn, qr_open_btn_event_cb,
                        LV_EVENT_CLICKED, NULL);

    settings_reset_button = lv_btn_create(parent);
    lv_obj_t *reset_label = lv_label_create(settings_reset_button);
    lv_label_set_text(reset_label, "Reset all");
    lv_obj_align(reset_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_pos(settings_reset_button, SETTINGS_ACTION_X(3), y_pos);
    lv_obj_set_size(settings_reset_button, SETTINGS_ACTION_W, SETTINGS_CTRL_H);
    lv_obj_set_style_bg_color(settings_reset_button, lv_color_hex(0xff4444), 0);
    lv_obj_set_style_text_color(settings_reset_button, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(settings_reset_button, UI_FONT_MENU, 0);
    lv_obj_set_style_radius(settings_reset_button, 8, 0);
    lv_obj_set_style_border_width(settings_reset_button, 0, 0);
    lv_obj_add_event_cb(settings_reset_button, reset_button_event_cb, LV_EVENT_CLICKED, NULL);

    y_pos += SETTINGS_ROW_H;

    // ========== Info Label ==========
    settings_info_label = lv_label_create(parent);
    lv_label_set_text(settings_info_label, "");
    lv_obj_set_width(settings_info_label, SETTINGS_FULL_W);
    lv_label_set_long_mode(settings_info_label, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(settings_info_label, 20, y_pos);
    lv_obj_set_style_text_color(settings_info_label, lv_color_hex(0x00ff00), 0);
    lv_obj_set_style_text_font(settings_info_label, UI_FONT_MENU, 0);

    y_pos += 40;

    /* Firmware-version block.
     *
     * Reads dev_settings RAM cache that main.c populates as each subsystem
     * comes up:
     *   P4 РІР‚вЂќ esp_app_get_description()->version (set near start of main)
     *   BT РІР‚вЂќ UART line "BT-VER:<v>" from the D1 Mini agent (set after
     *        bt_agent_ota_check_and_update)
     *   C6 РІР‚вЂќ slave version captured by c6_ota_check_and_update
     *
     * If a subsystem isn't up yet when Settings is opened for the very first
     * time, the fw_info_get_* returns "" and the row shows "(unknown)". */
#ifdef LV_REALDEVICE
    /* One row per processor this board actually carries. The dashboard-only
     * ESP32-S3 has neither of the P4's companions РІР‚вЂќ no BT agent (that is part
     * of the Android Auto path) and no ESP32-C6 (its Wi-Fi is on-chip) РІР‚вЂќ so
     * printing their versions there offered two permanent "(unknown)" rows for
     * hardware that does not exist. */
    const char *host_v = fw_info_get_p4();
    if (!*host_v) host_v = "(unknown)";
    char fw_buf[160];
    int fw_n = snprintf(fw_buf, sizeof(fw_buf),
                        "Firmware versions:\n"
                        "  Host     : %s", host_v);
#if CONFIG_AA_ENABLE
    const char *bt_v = fw_info_get_bt();
    if (!*bt_v) bt_v = "(unknown)";
    fw_n += snprintf(fw_buf + fw_n, sizeof(fw_buf) - (size_t)fw_n,
                     "\n  BT agent : %s", bt_v);
#endif
#if CONFIG_IDF_TARGET_ESP32P4
    const char *c6_v = fw_info_get_c6();
    if (!*c6_v) c6_v = "(unknown)";
    fw_n += snprintf(fw_buf + fw_n, sizeof(fw_buf) - (size_t)fw_n,
                     "\n  C6 slave : %s", c6_v);
#endif
    (void)fw_n;
    lv_obj_t *fw_label = lv_label_create(parent);
#if CONFIG_IDF_TARGET_ESP32P4
    /* Read the running board's partition table, not the build defaults:
     * OTA updates can leave an older table without a coredump partition. */
    const esp_partition_t *coredump = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    lv_label_set_text_fmt(fw_label, "%s\n  Coredump : %s", fw_buf,
                          coredump ? "present" : "missing");
#else
    lv_label_set_text(fw_label, fw_buf);
#endif
    lv_obj_set_pos(fw_label, 20, y_pos);
    lv_obj_set_style_text_color(fw_label, lv_color_hex(0x00E676), 0);
    lv_obj_set_style_text_font(fw_label, &lv_font_Orbitron_SemiBold_14, 0);
    lv_obj_set_style_text_line_space(fw_label, 4, 0);

    /* CAN bus health, next to the version block. Refreshed live by
     * settings_can_health_timer_cb while Settings is the active screen РІР‚вЂќ
     * the counter is exactly what you watch when hunting bus trouble. */
    settings_can_health_label = lv_label_create(parent);
    lv_obj_set_pos(settings_can_health_label, SETTINGS_WIDE_X, y_pos);
    lv_obj_set_style_text_color(settings_can_health_label, lv_color_hex(0x00E676), 0);
    lv_obj_set_style_text_font(settings_can_health_label, &lv_font_Orbitron_SemiBold_14, 0);
    s_can_health_last[0] = '\0';          /* fresh label РІР‚вЂќ force first paint */
    settings_can_health_refresh();
    if (!s_can_health_tmr) {
        s_can_health_tmr = lv_timer_create(settings_can_health_timer_cb, 1000, NULL);
    }
#elif defined(RPI3A_PORT)
    lv_obj_t *fw_label = lv_label_create(parent);
#ifndef RPI_APP_VERSION
#define RPI_APP_VERSION "1.4.12-rpi"
#endif
    extern const char *rpi_get_board_model(void);
    lv_label_set_text_fmt(fw_label, "Firmware versions:\n  Host     : %s\n  Platform : %s (Linux)",
                          RPI_APP_VERSION, rpi_get_board_model());
    lv_obj_set_pos(fw_label, 20, y_pos);
    lv_obj_set_style_text_color(fw_label, lv_color_hex(0x00E676), 0);
    lv_obj_set_style_text_font(fw_label, &lv_font_Orbitron_SemiBold_14, 0);
    lv_obj_set_style_text_line_space(fw_label, 4, 0);

    if (pal_has_cap(PAL_CAP_CAN)) {
        /* CAN / MCP2515 hardware status next to Firmware versions (mirrors ESP32-P4) */
        s_rpi_can_lbl = lv_label_create(parent);
        lv_obj_set_pos(s_rpi_can_lbl, SETTINGS_WIDE_X, y_pos);
        lv_obj_set_style_text_font(s_rpi_can_lbl, &lv_font_Orbitron_SemiBold_14, 0);
        lv_obj_set_style_text_line_space(s_rpi_can_lbl, 4, 0);

    } else {
        s_rpi_can_lbl = NULL;
    }

    /* Wi-Fi Client (Debug) section РІР‚вЂќ lets RPi join a router/hotspot for SSH & OTA */
    int wy = y_pos + 74;
    bool sta_en = false;
    char sta_ssid[65] = "", sta_pass[65] = "";
    rpi_wifi_sta_load(&sta_en, sta_ssid, sizeof(sta_ssid), sta_pass, sizeof(sta_pass));

    lv_obj_t *wifi_hdr = lv_label_create(parent);
    lv_label_set_text(wifi_hdr, "Wi-Fi Client (Debug):");
    lv_obj_set_pos(wifi_hdr, 20, wy + 6);
    lv_obj_set_style_text_color(wifi_hdr, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(wifi_hdr, &lv_font_Orbitron_SemiBold_14, 0);

    s_rpi_wifi_sw = lv_switch_create(parent);
    lv_obj_set_pos(s_rpi_wifi_sw, 220, wy);
    if (sta_en) lv_obj_add_state(s_rpi_wifi_sw, LV_STATE_CHECKED);
    lv_obj_add_event_cb(s_rpi_wifi_sw, rpi_wifi_apply_cb, LV_EVENT_VALUE_CHANGED, NULL);

    s_rpi_wifi_ip_lbl = lv_label_create(parent);
    lv_obj_set_pos(s_rpi_wifi_ip_lbl, 290, wy + 6);
    lv_obj_set_style_text_color(s_rpi_wifi_ip_lbl, lv_color_hex(0x62C2FF), 0);
    lv_obj_set_style_text_font(s_rpi_wifi_ip_lbl, &lv_font_Orbitron_SemiBold_14, 0);
    rpi_wifi_ip_refresh_cb(NULL);
    if (s_rpi_wifi_tmr) lv_timer_del(s_rpi_wifi_tmr);
    s_rpi_wifi_tmr = lv_timer_create(rpi_wifi_ip_refresh_cb, 1500, NULL);
    lv_obj_add_event_cb(parent, rpi_wifi_cleanup_cb, LV_EVENT_DELETE, NULL);

    wy += 34;
    lv_obj_t *wifi_warn = lv_label_create(parent);
    lv_label_set_text(wifi_warn, "Note: Android Auto Wireless does not work while Wi-Fi Client (Debug) is ON");
    lv_obj_set_pos(wifi_warn, 20, wy);
    lv_obj_set_style_text_color(wifi_warn, lv_color_hex(0xFFB020), 0);
    lv_obj_set_style_text_font(wifi_warn, &lv_font_Orbitron_SemiBold_14, 0);

    wy += 26;
    s_rpi_wifi_ssid = lv_textarea_create(parent);
    lv_textarea_set_one_line(s_rpi_wifi_ssid, true);
    lv_textarea_set_placeholder_text(s_rpi_wifi_ssid, "Wi-Fi SSID");
    lv_textarea_set_text(s_rpi_wifi_ssid, sta_ssid);
    lv_obj_set_size(s_rpi_wifi_ssid, 410, 42);
    lv_obj_set_pos(s_rpi_wifi_ssid, 20, wy);
    lv_obj_set_style_bg_color(s_rpi_wifi_ssid, lv_color_hex(0x141A24), 0);
    lv_obj_set_style_text_color(s_rpi_wifi_ssid, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_color(s_rpi_wifi_ssid, lv_color_hex(0x3A4A60), 0);
    lv_obj_add_event_cb(s_rpi_wifi_ssid, rpi_wifi_ta_focus_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *scan_btn = lv_btn_create(parent);
    lv_obj_set_size(scan_btn, 130, 42);
    lv_obj_set_pos(scan_btn, 442, wy);
    lv_obj_add_event_cb(scan_btn, rpi_wifi_scan_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *scan_lbl = lv_label_create(scan_btn);
    lv_label_set_text(scan_lbl, "Scan");
    lv_obj_set_style_text_font(scan_lbl, &lv_font_Orbitron_SemiBold_14, 0);
    lv_obj_center(scan_lbl);

    wy += 50;
    s_rpi_wifi_pass = lv_textarea_create(parent);
    lv_textarea_set_one_line(s_rpi_wifi_pass, true);
    lv_textarea_set_password_mode(s_rpi_wifi_pass, true);
    lv_textarea_set_placeholder_text(s_rpi_wifi_pass, "Password");
    lv_textarea_set_text(s_rpi_wifi_pass, sta_pass);
    lv_obj_set_size(s_rpi_wifi_pass, 410, 42);
    lv_obj_set_pos(s_rpi_wifi_pass, 20, wy);
    lv_obj_set_style_bg_color(s_rpi_wifi_pass, lv_color_hex(0x141A24), 0);
    lv_obj_set_style_text_color(s_rpi_wifi_pass, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_color(s_rpi_wifi_pass, lv_color_hex(0x3A4A60), 0);
    lv_obj_add_event_cb(s_rpi_wifi_pass, rpi_wifi_ta_focus_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *apply_btn = lv_btn_create(parent);
    lv_obj_set_size(apply_btn, 130, 42);
    lv_obj_set_pos(apply_btn, 442, wy);
    lv_obj_add_event_cb(apply_btn, rpi_wifi_connect_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *apply_lbl = lv_label_create(apply_btn);
    lv_label_set_text(apply_lbl, "Connect");
    lv_obj_set_style_text_font(apply_lbl, &lv_font_Orbitron_SemiBold_14, 0);
    lv_obj_center(apply_lbl);
    lv_obj_set_style_pad_bottom(parent, 32, 0);
#endif

    /* Uniform SPS HUD monochrome restyle pass over every Settings page. */
    for (int i = 0; i < SETTINGS_TAB_COUNT; i++) {
        lv_obj_t *pg = s_settings_pages[i];
        if (!pg) continue;
        uint32_t cnt = lv_obj_get_child_cnt(pg);
        for (uint32_t j = 0; j < cnt; j++) {
            lv_obj_t *c = lv_obj_get_child(pg, j);
            if (!c) continue;
            if (lv_obj_check_type(c, &lv_btn_class)) {
                /* Keep destructive red buttons (Reset) red-tinted; restyle all
                 * others to SPS HUD dark bordered charcoal. */
                lv_color_t cur = lv_obj_get_style_bg_color(c, LV_PART_MAIN);
                bool is_red = (cur.ch.red > 20 && cur.ch.green < 15 && cur.ch.blue < 15);
                if (is_red) {
                    lv_obj_set_style_bg_color(c, lv_color_hex(0x2A0B0E), LV_PART_MAIN);
                    lv_obj_set_style_border_color(c, lv_color_hex(0xFF3B30), LV_PART_MAIN);
                    lv_obj_set_style_text_color(c, lv_color_hex(0xFF3B30), LV_PART_MAIN);
                } else {
                    lv_obj_set_style_bg_color(c, lv_color_hex(0x141820), LV_PART_MAIN);
                    lv_obj_set_style_bg_color(c, lv_color_hex(0x252C38), LV_STATE_PRESSED);
                    lv_obj_set_style_border_color(c, lv_color_hex(0x2A313D), LV_PART_MAIN);
                    lv_obj_set_style_text_color(c, lv_color_hex(0xF4F7FA), LV_PART_MAIN);
                }
                lv_obj_set_style_border_width(c, 1, LV_PART_MAIN);
                lv_obj_set_style_radius(c, 6, LV_PART_MAIN);
                lv_obj_set_style_shadow_width(c, 0, LV_PART_MAIN);
                lv_obj_set_style_text_font(c, &lv_font_Orbitron_SemiBold_16, LV_PART_MAIN);
                lv_obj_t *blbl = lv_obj_get_child(c, 0);
                if (blbl && lv_obj_check_type(blbl, &lv_label_class)) {
                    lv_obj_set_style_text_font(blbl, &lv_font_Orbitron_SemiBold_16, LV_PART_MAIN);
                }
            } else if (lv_obj_check_type(c, &lv_dropdown_class)) {
                lv_obj_set_style_bg_color(c, lv_color_hex(0x141820), LV_PART_MAIN);
                lv_obj_set_style_border_color(c, lv_color_hex(0x2A313D), LV_PART_MAIN);
                lv_obj_set_style_border_width(c, 1, LV_PART_MAIN);
                lv_obj_set_style_radius(c, 6, LV_PART_MAIN);
                lv_obj_set_style_text_color(c, lv_color_hex(0xF4F7FA), LV_PART_MAIN);
            } else if (lv_obj_check_type(c, &lv_switch_class)) {
                lv_obj_set_style_bg_color(c, lv_color_hex(0x181E27), LV_PART_MAIN);
                lv_obj_set_style_border_color(c, lv_color_hex(0x2A313D), LV_PART_MAIN);
                lv_obj_set_style_border_width(c, 1, LV_PART_MAIN);
                lv_obj_set_style_bg_color(c, lv_color_hex(0x00E676),
                                          LV_PART_INDICATOR | LV_STATE_CHECKED);
                lv_obj_set_style_bg_color(c, lv_color_hex(0xF4F7FA), LV_PART_KNOB);
            } else if (lv_obj_check_type(c, &lv_slider_class)) {
                lv_obj_set_style_bg_color(c, lv_color_hex(0x141820), LV_PART_MAIN);
                lv_obj_set_style_border_color(c, lv_color_hex(0x2A313D), LV_PART_MAIN);
                lv_obj_set_style_border_width(c, 1, LV_PART_MAIN);
                lv_obj_set_style_bg_color(c, lv_color_hex(0xF4F7FA), LV_PART_INDICATOR);
                lv_obj_set_style_bg_color(c, lv_color_hex(0xFFFFFF), LV_PART_KNOB);
            }
        }
    }
}

/* ======================================================================== *
 *  Cockpit theme (theme 0) РІР‚вЂќ the default GUI Guider dashboard, wrapped in
 *  the dashboard-theme interface. The static cockpit_*() render functions
 *  above are the implementation; the table below binds them to the registry.
 *  The public update_*() entry points are the dispatchers in
 *  dashboard_theme.c, which forward to whichever theme's ops are active.
 * ======================================================================== */

static lv_obj_t *cockpit_create(void)
{
    /* (Re)build the GUI Guider dashboard screen and apply per-screen chrome.
     * setup_scr_dashboard_Classic() points guider_ui.dashboard_Classic at the fresh screen. */
    setup_scr_dashboard_Classic(&guider_ui);
    cockpit_screen_init(&guider_ui);
    return guider_ui.dashboard_Classic;
}

static void cockpit_destroy(void)
{
    /* The screen object itself is freed by the switcher. Reset the cached power
     * inputs so a rebuilt cockpit recomputes from scratch; the per-setter dedup
     * caches re-sync via the units-epoch bump in cockpit_screen_init(). */
    s_cockpit_last_current_a = 0.0f;
    s_cockpit_last_voltage_v = 0.0f;
    atomic_store(&s_cockpit_speed_value, 0);
    atomic_store(&s_cockpit_battery_proc_value, 0);

    /* The Settings power-max handler calls cockpit_refresh_power_max_label() to
     * live-preview the "X.X KW" caption; once our screen is freed that widget
     * pointer dangles. NULL it so the function's own guard short-circuits while
     * another theme is active. setup_scr_dashboard_Classic() repopulates it on rebuild. */
    guider_ui.dashboard_Classic_power_max_val = NULL;
}

static lv_obj_t *cockpit_music_tile(void)
{
    return guider_ui.dashboard_Classic_music_info_tile;
}

static const dashboard_theme_ops_t cockpit_ops = {
    .speed                 = cockpit_speed,
    .current               = cockpit_current,
    .battery_proc          = cockpit_battery_proc,
    .battery_voltage       = cockpit_battery_voltage,
    .battery_temp          = cockpit_battery_temp,
    .temp_fet              = cockpit_temp_fet,
    .temp_motor            = cockpit_temp_motor,
    .trip                  = cockpit_trip,
    .range                 = cockpit_range,
    .odometer              = cockpit_odometer,
    .amp_hours             = cockpit_amp_hours,
    .uptime                = cockpit_uptime,
    .fps                   = cockpit_fps,
    .ble_status            = cockpit_ble_status,
    .esc_connection_status = cockpit_esc_connection_status,
    .cruise_control_status = cockpit_cruise_control_status,
    .cruise_speed          = cockpit_cruise_speed,
    .mode_text             = cockpit_mode_text,
    .units_changed         = cockpit_units_changed,
    .cur_time              = cockpit_cur_time,
    .cur_time_hm           = cockpit_cur_time_hm,
    .hide_cur_time         = cockpit_hide_cur_time,
    .hide_mode_text        = cockpit_hide_mode_text,
    .navigation_icon       = cockpit_navigation_icon,
    .navigation_text       = cockpit_navigation_text,
    .music_text            = cockpit_music_text,
    .brightness_gesture    = cockpit_brightness_gesture,
};

static const dashboard_theme_t cockpit_theme = {
    .id         = "cockpit",
    .name       = "Cockpit",
    .create     = cockpit_create,
    .destroy    = cockpit_destroy,
    .music_tile = cockpit_music_tile,
    .ops        = &cockpit_ops,
};

/* One-time init: NVS-backed settings, the format-notice timer, and the theme
 * registry. Idempotent. Theme registration order == dropdown order; index 0
 * (cockpit) is the default stored in dev_settings ("dash_theme"). */
void custom_init_once(void)
{
    static bool done;
    if (done) return;
    done = true;

    settings_wrapper_init();
    debug_overlay_init();

    /* Use Orbitron as the global default LVGL theme font across all screens. */
    lv_disp_t *disp = lv_disp_get_default();
    if (disp) {
        lv_disp_set_theme(disp,
                          lv_theme_default_init(disp,
                                                lv_color_hex(0x00E676),
                                                lv_color_hex(0x38BDF8),
                                                true,
                                                &lv_font_Orbitron_SemiBold_14));
    }

#ifdef LV_REALDEVICE
    /* Watch for the one-time backup-FS format and show a notice while it runs. */
    if (!s_fmt_overlay_tmr) {
        s_fmt_overlay_tmr = lv_timer_create(fmt_overlay_timer_cb, 200, NULL);
    }
#endif

    dashboard_theme_register(&cockpit_theme);   /* idx 0 (default) */
    /* theme_ref ("Minimal (ref)") is a scaffold/reference theme РІР‚вЂќ not exposed
     * in the Settings dropdown. Re-enable by calling theme_ref_register() here
     * (it would take the next free index). See theme_ref.c. */
    /* Append new themes at the END so saved NVS theme indices stay stable. */

    /* Auto-register every convention-named dashboard_* GUI Guider screen. The
     * registrar is code-generated from gui_guider.h РІР‚вЂќ by
     * components/vesc_ui/CMakeLists.txt for the firmware and by
     * lvgl-simulator/Makefile for the desktop build, so both see the same set
     * of themes. See scripts/gen_dashboard_themes.py + theme_generic.h.
     * Appended last, so these take the indices after the hand-written themes. */
    dashboard_themes_auto_register_all();

    /* Cyberpunk-amber reskin (design_handoff_vesc_dashboard, Variant A) РІР‚вЂќ
     * hand-written ops, so it is skipped by the generic registrar. Registered
     * last to keep every existing NVS theme index stable. 800Р“вЂ”480 only. */
#ifdef SVD_WIDE_UI
    theme_dashboard_amber_register();
    theme_arc_register();
    theme_sps_hud_register();
#endif
}

/* Simulator / desktop-port entry point. setup_ui() already built and loaded the
 * cockpit screen before this runs, so register themes, apply the per-screen
 * chrome, and adopt the cockpit as active WITHOUT rebuilding it. The device path
 * (components/vesc_ui/vesc_ui.c) instead calls custom_init_once() +
 * dashboard_theme_build(saved_index). */
void custom_init(lv_ui *ui)
{
    custom_init_once();
    cockpit_screen_init(ui);
    dashboard_theme_adopt(0);
}

