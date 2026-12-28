/*
    Copyright 2026 Super VESC Display

    "SPS HUD" dashboard theme — inspired by the Speed Savage Phantom 4.3"
    motorsport HUD (800x480).

    Layout (800x480):
      - Top status bar (y=0..42): Mode pill (E/N/S), BT icon, Cruise badge,
        VESC / TRIPS quick links, RANGE, Voltage (tap-to-reveal), Battery % +
        horizontal battery bar (tap -> BMS), Settings gear button.
      - Left telemetry column (x=12..138, y=50..468): REAR / DRIVE
        4 cards: PH A, BAT A, CTRL °C, MTR °C (vivid red fill on overheat).
      - Left vertical load bar (x=148..180, y=50..468): OK/ERR badge + bar.
      - Center stage (x=190..610, y=50..468):
          * Top status banner (REGEN green / STOP red / WARN / CRUISE cyan)
          * Giant Orbitron 120px speed readout + KM/H (MPH) unit
          * Bordered Power box (+4.7 kW / -1.7 kW) + horizontal power bar
          * 2x2 Trip/Time/Used/Odo telemetry grid (tap -> Trip Statistics)
          * Compact bottom Music tile attach point
      - Right vertical load bar (x=620..652, y=50..468): OK/LOST badge + bar.
      - Right telemetry column (x=662..788, y=50..468): FRONT (dual-head) or
        PEAK (single-head: MAX SPD, MAX KW, MAX A, MIN V).
*/

#include "theme_sps_hud.h"
#include "ui_geom.h"
#include "dashboard_theme.h"
#include "settings_wrapper.h"
#include "sps_hud_icons.h"
#include "gui_guider.h"
#include "custom.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

LV_FONT_DECLARE(lv_font_Orbitron_Bold_120)
LV_FONT_DECLARE(lv_font_Orbitron_Bold_36)
LV_FONT_DECLARE(lv_font_Orbitron_Bold_26)
LV_FONT_DECLARE(lv_font_Orbitron_SemiBold_18)
LV_FONT_DECLARE(lv_font_Orbitron_SemiBold_12)

/* ---- SPS HUD Palette ---------------------------------------------------- */
#define SPS_BG         lv_color_hex(0x040507)
#define SPS_CARD       lv_color_hex(0x0C0F14)
#define SPS_CARD_HI    lv_color_hex(0x121720)
#define SPS_BORDER     lv_color_hex(0x1E242E)
#define SPS_BORDER_HI  lv_color_hex(0x2D3544)
#define SPS_TRACK      lv_color_hex(0x131820)
#define SPS_WHITE      lv_color_hex(0xF4F7FA)
#define SPS_MUTED      lv_color_hex(0x6B7485)
#define SPS_DIM        lv_color_hex(0x3A4252)
#define SPS_CYAN       lv_color_hex(0x38BDF8)
#define SPS_GREEN      lv_color_hex(0x00E676)
#define SPS_GREEN_BG   lv_color_hex(0x062919)
#define SPS_AMBER      lv_color_hex(0xFFB02E)
#define SPS_RED        lv_color_hex(0xFF3B30)
#define SPS_RED_FILL   lv_color_hex(0xDC2626)
#define SPS_RED_BG     lv_color_hex(0x2A0B0E)

typedef struct {
    lv_obj_t *card;
    lv_obj_t *title;
    lv_obj_t *val;
} sps_card_t;

static struct {
    lv_obj_t  *screen;

    /* Top bar */
    lv_obj_t  *mode_pill;
    lv_obj_t  *mode_lbl;
    lv_obj_t  *bt_img;
    lv_obj_t  *cruise_pill;
    lv_obj_t  *cruise_lbl;
    lv_obj_t  *clock_lbl;
    lv_obj_t  *fps_lbl;
    lv_obj_t  *range_val;
    lv_obj_t  *volt_val;
    lv_obj_t  *batt_pct;
    lv_obj_t  *batt_bar;

    /* Left column (REAR / DRIVE) */
    lv_obj_t  *left_hdr;
    sps_card_t l_ph;
    sps_card_t l_bat;
    sps_card_t l_ctrl;
    sps_card_t l_mtr;

    /* Left & Right vertical bars */
    lv_obj_t  *l_status;
    lv_obj_t  *l_bar;
    lv_obj_t  *r_status;
    lv_obj_t  *r_bar;

    /* Right column (FRONT / PEAK) */
    lv_obj_t  *right_hdr;
    sps_card_t r_c0;
    sps_card_t r_c1;
    sps_card_t r_c2;
    sps_card_t r_c3;

    /* Center hero */
    lv_obj_t  *banner;
    lv_obj_t  *banner_tag;
    lv_obj_t  *banner_txt;
    lv_obj_t  *speed_lbl;
    lv_obj_t  *speed_unit;
    lv_obj_t  *power_box;
    lv_obj_t  *power_lbl;
    lv_obj_t  *power_bar;

    /* Bottom 2x2 trip strip */
    lv_obj_t  *trip_val;
    lv_obj_t  *time_val;
    lv_obj_t  *used_val;
    lv_obj_t  *odo_val;

    /* Music & Navigation bottom center slot */
    lv_obj_t  *music_tile;
    lv_obj_t  *song_lbl;
    lv_obj_t  *nav_box;
    lv_obj_t  *nav_img;
    lv_obj_t  *nav_lbl;
    lv_img_dsc_t nav_dsc;

    /* Invisible full-screen brightness drag slider (toggled via Settings) */
    lv_obj_t  *bright_slider;
} s;

static float s_last_batt_a;
static float s_last_motor_a;
static bool  s_have_motor_a;
static float s_last_volt_v;
static float s_last_fet_c;
static float s_last_mtr_c;
static float s_last_ah;
static float s_max_speed_kmh;
static float s_max_power_kw;
static float s_max_batt_a;
static float s_min_volt_v;
static bool  s_esc_connected = true;
static bool  s_cruise_active;
static float s_cruise_kmh;
static bool  s_dual_mode;

/* ---- widget builders ---------------------------------------------------- */

static lv_obj_t *mk_lbl(lv_obj_t *parent, const char *txt, const lv_font_t *font,
                        lv_color_t col, lv_coord_t x, lv_coord_t y,
                        lv_coord_t w, lv_text_align_t align)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, font, LV_PART_MAIN);
    lv_obj_set_style_text_color(l, col, LV_PART_MAIN);
    lv_obj_set_pos(l, x, y);
    if (w > 0) lv_obj_set_width(l, w);
    lv_obj_set_style_text_align(l, align, LV_PART_MAIN);
    return l;
}

static lv_obj_t *mk_hline(lv_obj_t *parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_color_t col)
{
    lv_obj_t *l = lv_obj_create(parent);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w, 1);
    lv_obj_set_style_bg_color(l, col, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(l, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(l, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(l, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(l, 0, LV_PART_MAIN);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_SCROLLABLE);
    return l;
}

static sps_card_t mk_card(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                          lv_coord_t w, lv_coord_t h, const char *title,
                          lv_text_align_t align)
{
    sps_card_t c;
    c.card = lv_obj_create(parent);
    lv_obj_set_pos(c.card, x, y);
    lv_obj_set_size(c.card, w, h);
    lv_obj_clear_flag(c.card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(c.card, SPS_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(c.card, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(c.card, SPS_BORDER, LV_PART_MAIN);
    lv_obj_set_style_border_width(c.card, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(c.card, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_all(c.card, 0, LV_PART_MAIN);

    c.title = mk_lbl(c.card, title, &lv_font_Orbitron_SemiBold_12, SPS_MUTED,
                     8, 8, w - 16, align);
    c.val   = mk_lbl(c.card, "--", &lv_font_Orbitron_Bold_36, SPS_WHITE,
                     6, 36, w - 12, align);
    return c;
}

static lv_obj_t *mk_vbar(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                         lv_coord_t w, lv_coord_t h)
{
    lv_obj_t *b = lv_bar_create(parent);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_bar_set_range(b, 0, 100);
    lv_bar_set_value(b, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(b, SPS_TRACK, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(b, SPS_BORDER, LV_PART_MAIN);
    lv_obj_set_style_border_width(b, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(b, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_all(b, 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(b, SPS_WHITE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(b, 2, LV_PART_INDICATOR);
    return b;
}

static void set_bar_val(lv_obj_t *bar, int v, lv_color_t col)
{
    if (!bar) return;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    if (lv_bar_get_value(bar) != v) lv_bar_set_value(bar, v, LV_ANIM_OFF);
    dash_set_bg_color(bar, col, LV_PART_INDICATOR);
}

static lv_color_t batt_color(int pct)
{
    if (pct > 50) return SPS_GREEN;
    if (pct > 20) return SPS_AMBER;
    return SPS_RED;
}

/* Paint a temperature card with SPS HUD alert styling:
 * normal -> dark card + white digits;
 * warm   -> dark card + amber digits;
 * hot    -> vivid solid red card fill + pure white digits (matches video 00:32). */
static void paint_temp_card(sps_card_t *c, float temp_c, float warn_c, float crit_c)
{
    if (!c->card || !c->val) return;
    if (!isfinite(temp_c)) {
        dash_label_set(c->val, "--");
        dash_set_bg_color(c->card, SPS_CARD, LV_PART_MAIN);
        dash_set_text_color(c->val, SPS_DIM, LV_PART_MAIN);
        dash_set_text_color(c->title, SPS_MUTED, LV_PART_MAIN);
        return;
    }
    int disp = (int)settings_wrapper_temp_to_display(temp_c);
    char buf[12];
    snprintf(buf, sizeof(buf), "%d", disp);
    dash_label_set(c->val, buf);

    if (temp_c >= crit_c) {
        dash_set_bg_color(c->card, SPS_RED_FILL, LV_PART_MAIN);
        dash_set_text_color(c->val, SPS_WHITE, LV_PART_MAIN);
        dash_set_text_color(c->title, SPS_WHITE, LV_PART_MAIN);
    } else if (temp_c >= warn_c) {
        dash_set_bg_color(c->card, SPS_CARD, LV_PART_MAIN);
        dash_set_text_color(c->val, SPS_AMBER, LV_PART_MAIN);
        dash_set_text_color(c->title, SPS_MUTED, LV_PART_MAIN);
    } else {
        dash_set_bg_color(c->card, SPS_CARD, LV_PART_MAIN);
        dash_set_text_color(c->val, SPS_WHITE, LV_PART_MAIN);
        dash_set_text_color(c->title, SPS_MUTED, LV_PART_MAIN);
    }
}

static void refresh_banner(void)
{
    if (!s.banner) return;

    float kw = s_last_batt_a * s_last_volt_v / 1000.0f;
    bool overheat = (isfinite(s_last_mtr_c) && s_last_mtr_c >= 90.0f) ||
                    (isfinite(s_last_fet_c) && s_last_fet_c >= 80.0f);

    if (!s_esc_connected) {
        lv_obj_clear_flag(s.banner, LV_OBJ_FLAG_HIDDEN);
        dash_set_bg_color(s.banner, SPS_RED_BG, LV_PART_MAIN);
        lv_obj_set_style_border_color(s.banner, SPS_RED, LV_PART_MAIN);
        dash_set_bg_color(s.banner_tag, SPS_RED, LV_PART_MAIN);
        dash_label_set(s.banner_tag, "STOP");
        dash_set_text_color(s.banner_txt, SPS_RED, LV_PART_MAIN);
        dash_label_set(s.banner_txt, "ESC DISCONNECTED");
        return;
    }

    if (overheat) {
        lv_obj_clear_flag(s.banner, LV_OBJ_FLAG_HIDDEN);
        dash_set_bg_color(s.banner, SPS_RED_BG, LV_PART_MAIN);
        lv_obj_set_style_border_color(s.banner, SPS_RED, LV_PART_MAIN);
        dash_set_bg_color(s.banner_tag, SPS_RED, LV_PART_MAIN);
        dash_label_set(s.banner_tag, "WARN");
        dash_set_text_color(s.banner_txt, SPS_RED, LV_PART_MAIN);
        dash_label_set(s.banner_txt, "OVERHEAT DETECTED");
        return;
    }

    if (isfinite(kw) && kw <= -0.15f) {
        char buf[32];
        snprintf(buf, sizeof(buf), "REGEN  %.0f W", fabsf(kw) * 1000.0f);
        lv_obj_clear_flag(s.banner, LV_OBJ_FLAG_HIDDEN);
        dash_set_bg_color(s.banner, SPS_GREEN_BG, LV_PART_MAIN);
        lv_obj_set_style_border_color(s.banner, SPS_GREEN, LV_PART_MAIN);
        dash_set_bg_color(s.banner_tag, SPS_GREEN, LV_PART_MAIN);
        dash_label_set(s.banner_tag, "OK");
        dash_set_text_color(s.banner_txt, SPS_GREEN, LV_PART_MAIN);
        dash_label_set(s.banner_txt, buf);
        return;
    }

    if (s_cruise_active) {
        char buf[32];
        snprintf(buf, sizeof(buf), "CRUISE  %d %s",
                 (int)settings_wrapper_speed_to_display(s_cruise_kmh),
                 settings_wrapper_speed_unit());
        lv_obj_clear_flag(s.banner, LV_OBJ_FLAG_HIDDEN);
        dash_set_bg_color(s.banner, lv_color_hex(0x082032), LV_PART_MAIN);
        lv_obj_set_style_border_color(s.banner, SPS_CYAN, LV_PART_MAIN);
        dash_set_bg_color(s.banner_tag, SPS_CYAN, LV_PART_MAIN);
        dash_label_set(s.banner_tag, "CC");
        dash_set_text_color(s.banner_txt, SPS_CYAN, LV_PART_MAIN);
        dash_label_set(s.banner_txt, buf);
        return;
    }

    lv_obj_add_flag(s.banner, LV_OBJ_FLAG_HIDDEN);
}

static void refresh_power_and_bars(void)
{
    float pmax = settings_wrapper_get_power_max_kw();
    if (pmax <= 0.1f) pmax = 4.5f;

    float kw = s_last_batt_a * s_last_volt_v / 1000.0f;
    bool regen = isfinite(kw) && kw < -0.05f;

    if (!isfinite(kw)) {
        dash_label_set(s.power_lbl, "-- kW");
        dash_set_text_color(s.power_lbl, SPS_DIM, LV_PART_MAIN);
        set_bar_val(s.power_bar, 0, SPS_DIM);
        set_bar_val(s.l_bar, 0, SPS_DIM);
        set_bar_val(s.r_bar, 0, SPS_DIM);
        refresh_banner();
        return;
    }

    char buf[20];
    snprintf(buf, sizeof(buf), "%s %.1f kW", (kw < -0.05f) ? "-" : "+", fabsf(kw));
    dash_label_set(s.power_lbl, buf);

    float ratio = fabsf(kw) / pmax;
    if (ratio > 1.0f) ratio = 1.0f;
    int pct = (int)(ratio * 100.0f + 0.5f);

    lv_color_t col;
    if (regen)            col = SPS_GREEN;
    else if (ratio > 0.85f) col = SPS_RED;
    else if (ratio > 0.60f) col = SPS_AMBER;
    else                  col = SPS_WHITE;

    dash_set_text_color(s.power_lbl, regen ? SPS_GREEN : SPS_WHITE, LV_PART_MAIN);
    set_bar_val(s.power_bar, pct, col);

    /* Left vertical bar: phase/drive load; Right vertical bar: symmetric load */
    set_bar_val(s.l_bar, pct, col);
    set_bar_val(s.r_bar, pct, col);

    /* Phase current display on left card */
    float ph = s_have_motor_a ? s_last_motor_a : (s_last_batt_a * 1.6f);
    if (s.l_ph.val) {
        char pbuf[12];
        snprintf(pbuf, sizeof(pbuf), "%d", (int)fabsf(ph));
        dash_label_set(s.l_ph.val, pbuf);
        dash_set_text_color(s.l_ph.val, (ph < -1.0f) ? SPS_GREEN : SPS_WHITE, LV_PART_MAIN);
    }
    if (s.l_bat.val) {
        char bbuf[12];
        snprintf(bbuf, sizeof(bbuf), "%d", (int)fabsf(s_last_batt_a));
        dash_label_set(s.l_bat.val, bbuf);
        dash_set_text_color(s.l_bat.val, (s_last_batt_a < -1.0f) ? SPS_GREEN : SPS_WHITE, LV_PART_MAIN);
    }

    /* Right column in dual-head mode mirrors phase/batt split; in single-head
     * mode it displays live PEAK / PACK telemetry so every card stays useful. */
    if (s_dual_mode) {
        if (s.r_c0.val) {
            char pbuf[12];
            snprintf(pbuf, sizeof(pbuf), "%d", (int)fabsf(ph));
            dash_label_set(s.r_c0.val, pbuf);
            dash_set_text_color(s.r_c0.val, (ph < -1.0f) ? SPS_GREEN : SPS_WHITE, LV_PART_MAIN);
        }
        if (s.r_c1.val) {
            char bbuf[12];
            snprintf(bbuf, sizeof(bbuf), "%d", (int)fabsf(s_last_batt_a));
            dash_label_set(s.r_c1.val, bbuf);
            dash_set_text_color(s.r_c1.val, (s_last_batt_a < -1.0f) ? SPS_GREEN : SPS_WHITE, LV_PART_MAIN);
        }
    }

    refresh_banner();
}

static void refresh_right_column_mode(bool dual)
{
    if (dual == s_dual_mode) return;
    s_dual_mode = dual;
    if (!s.right_hdr) return;

    if (dual) {
        dash_label_set(s.left_hdr,  "REAR");
        dash_label_set(s.right_hdr, "FRONT");
        dash_label_set(s.r_c0.title, "PH A");
        dash_label_set(s.r_c1.title, "BAT A");
        dash_label_set(s.r_c2.title, "CTRL °C");
        dash_label_set(s.r_c3.title, "MTR °C");
    } else {
        dash_label_set(s.left_hdr,  "DRIVE");
        dash_label_set(s.right_hdr, "PEAK");
        dash_label_set(s.r_c0.title, "MAX SPD");
        dash_label_set(s.r_c1.title, "MAX KW");
        dash_label_set(s.r_c2.title, "MAX A");
        dash_label_set(s.r_c3.title, "MIN V");
    }
}

static void refresh_single_head_right_cards(void)
{
    if (s_dual_mode) return;
    char buf[16];
    if (s.r_c0.val) {
        snprintf(buf, sizeof(buf), "%d", (int)settings_wrapper_speed_to_display(s_max_speed_kmh));
        dash_label_set(s.r_c0.val, buf);
        dash_set_text_color(s.r_c0.val, SPS_WHITE, LV_PART_MAIN);
    }
    if (s.r_c1.val) {
        snprintf(buf, sizeof(buf), "%.1f", s_max_power_kw);
        dash_label_set(s.r_c1.val, buf);
        dash_set_text_color(s.r_c1.val, SPS_AMBER, LV_PART_MAIN);
    }
    if (s.r_c2.val) {
        if (s_max_batt_a > 0.05f)
            snprintf(buf, sizeof(buf), "%d", (int)(s_max_batt_a + 0.5f));
        else
            snprintf(buf, sizeof(buf), "--");
        dash_label_set(s.r_c2.val, buf);
        dash_set_bg_color(s.r_c2.card, SPS_CARD, LV_PART_MAIN);
        dash_set_text_color(s.r_c2.val, SPS_CYAN, LV_PART_MAIN);
    }
    if (s.r_c3.val) {
        if (s_min_volt_v > 5.0f && isfinite(s_min_volt_v))
            snprintf(buf, sizeof(buf), "%.1f", s_min_volt_v);
        else
            snprintf(buf, sizeof(buf), "--");
        dash_label_set(s.r_c3.val, buf);
        dash_set_bg_color(s.r_c3.card, SPS_CARD, LV_PART_MAIN);
        dash_set_text_color(s.r_c3.val, SPS_WHITE, LV_PART_MAIN);
    }
}

/* ---- navigation callbacks ----------------------------------------------- */

static void sps_settings_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    ui_load_scr_animation(&guider_ui, &guider_ui.settings,
                          guider_ui.settings_del,
                          &guider_ui.dashboard_Classic_del,
                          setup_scr_settings, LV_SCR_LOAD_ANIM_NONE,
                          0, 0, false, false);
}

static void sps_vesc_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    run_vesc_tool_menu();
}

static void sps_stats_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    show_trips_statistics();
}

static void sps_bright_slider_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
    lv_obj_t *sl = lv_event_get_target(e);
    dashboard_brightness_slider_changed(lv_slider_get_value(sl));
}

/* ---- theme ops ---------------------------------------------------------- */

static void sps_speed(float kmh)
{
    if (!s.speed_lbl) return;
    if (!isfinite(kmh)) {
        dash_label_set(s.speed_lbl, "--");
        return;
    }
    int disp = (int)(settings_wrapper_speed_to_display(kmh) + 0.5f);
    if (disp < 0) disp = 0;
    else if (disp > 999) disp = 999;
    char buf[8];
    snprintf(buf, sizeof(buf), "%d", disp);
    dash_label_set(s.speed_lbl, buf);
}

static void sps_current(float a)
{
    s_last_batt_a = a;
    if (isfinite(a) && fabsf(a) > s_max_batt_a) s_max_batt_a = fabsf(a);
    refresh_power_and_bars();
    refresh_single_head_right_cards();
}

static void sps_motor_current(float a)
{
    s_last_motor_a = a;
    s_have_motor_a = isfinite(a);
    refresh_power_and_bars();
}

static void sps_battery_voltage(float v)
{
    s_last_volt_v = v;
    if (isfinite(v) && v > 5.0f && (s_min_volt_v <= 0.0f || v < s_min_volt_v)) {
        s_min_volt_v = v;
    }
    if (s.volt_val) {
        char buf[16];
        if (isfinite(v)) snprintf(buf, sizeof(buf), "%.1f V", v);
        else             snprintf(buf, sizeof(buf), "--.- V");
        dash_label_set(s.volt_val, buf);
    }
    refresh_power_and_bars();
    refresh_single_head_right_cards();
}

static void sps_battery_proc(float pct)
{
    if (!s.batt_pct) return;
    if (!isfinite(pct)) {
        dash_label_set(s.batt_pct, "--%");
        dash_set_text_color(s.batt_pct, SPS_DIM, LV_PART_MAIN);
        set_bar_val(s.batt_bar, 0, SPS_DIM);
        return;
    }
    int v = (int)(pct + 0.5f);
    if (v < 0) v = 0; else if (v > 100) v = 100;
    lv_color_t c = batt_color(v);
    char buf[8];
    snprintf(buf, sizeof(buf), "%d%%", v);
    dash_label_set(s.batt_pct, buf);
    dash_set_text_color(s.batt_pct, c, LV_PART_MAIN);
    set_bar_val(s.batt_bar, v, c);
}

static void sps_temp_fet(float c)
{
    s_last_fet_c = c;
    paint_temp_card(&s.l_ctrl, c, 65.0f, 80.0f);

    float f2 = 0.0f, m2 = 0.0f;
    bool dual = settings_wrapper_head2_temps(&f2, &m2);
    refresh_right_column_mode(dual);
    if (dual) {
        paint_temp_card(&s.r_c2, f2, 65.0f, 80.0f);
        dash_label_set(s.r_status, "OK");
        dash_set_text_color(s.r_status, SPS_GREEN, LV_PART_MAIN);
    } else {
        refresh_single_head_right_cards();
    }
    refresh_banner();
}

static void sps_temp_motor(float c)
{
    s_last_mtr_c = c;
    paint_temp_card(&s.l_mtr, c, 75.0f, 90.0f);

    float f2 = 0.0f, m2 = 0.0f;
    bool dual = settings_wrapper_head2_temps(&f2, &m2);
    refresh_right_column_mode(dual);
    if (dual) {
        paint_temp_card(&s.r_c3, m2, 75.0f, 90.0f);
    }
    refresh_banner();
}

static void sps_trip(float km)
{
    if (!s.trip_val) return;
    char buf[20];
    if (isfinite(km))
        snprintf(buf, sizeof(buf), "%.1f %s",
                 settings_wrapper_dist_to_display(km),
                 settings_wrapper_dist_unit());
    else
        snprintf(buf, sizeof(buf), "-- %s", settings_wrapper_dist_unit());
    dash_label_set(s.trip_val, buf);
}

static void sps_range(float km)
{
    if (!s.range_val) return;
    char buf[20];
    if (isfinite(km))
        snprintf(buf, sizeof(buf), "%.0f %s",
                 settings_wrapper_dist_to_display(km),
                 settings_wrapper_dist_unit());
    else
        snprintf(buf, sizeof(buf), "-- %s", settings_wrapper_dist_unit());
    dash_label_set(s.range_val, buf);
}

static void sps_odometer(float km)
{
    if (!s.odo_val) return;
    char buf[20];
    if (isfinite(km))
        snprintf(buf, sizeof(buf), "%d %s",
                 (int)settings_wrapper_dist_to_display(km),
                 settings_wrapper_dist_unit());
    else
        snprintf(buf, sizeof(buf), "-- %s", settings_wrapper_dist_unit());
    dash_label_set(s.odo_val, buf);
}

static void sps_amp_hours(float ah)
{
    s_last_ah = ah;
    if (s.used_val) {
        char buf[20];
        if (isfinite(ah)) snprintf(buf, sizeof(buf), "%.1f Ah", ah);
        else              snprintf(buf, sizeof(buf), "-- Ah");
        dash_label_set(s.used_val, buf);
    }
    refresh_single_head_right_cards();
}

static void sps_uptime(uint32_t ms)
{
    if (!s.time_val) return;
    uint32_t sec = ms / 1000u;
    uint32_t mins = sec / 60u;
    char buf[20];
    if (mins >= 60u)
        snprintf(buf, sizeof(buf), "%uh %02um", (unsigned)(mins / 60u), (unsigned)(mins % 60u));
    else
        snprintf(buf, sizeof(buf), "%u min", (unsigned)mins);
    dash_label_set(s.time_val, buf);
}

static void sps_ble_status(bool connected)
{
    if (!s.bt_img) return;
    lv_obj_set_style_img_recolor(s.bt_img, connected ? SPS_CYAN : SPS_DIM, LV_PART_MAIN);
}

static void sps_esc_connection_status(bool connected)
{
    s_esc_connected = connected;
    if (s.l_status) {
        dash_label_set(s.l_status, connected ? "OK" : "ERR");
        dash_set_text_color(s.l_status, connected ? SPS_GREEN : SPS_RED, LV_PART_MAIN);
    }
    if (s.r_status) {
        dash_label_set(s.r_status, connected ? "OK" : "LOST");
        dash_set_text_color(s.r_status, connected ? SPS_GREEN : SPS_RED, LV_PART_MAIN);
    }
    refresh_banner();
}

static void sps_cruise_control_status(bool active)
{
    s_cruise_active = active;
    if (s.cruise_pill) {
        if (active) lv_obj_clear_flag(s.cruise_pill, LV_OBJ_FLAG_HIDDEN);
        else        lv_obj_add_flag(s.cruise_pill, LV_OBJ_FLAG_HIDDEN);
    }
    refresh_banner();
}

static void sps_cruise_speed(float kmh)
{
    s_cruise_kmh = kmh;
    if (s.cruise_lbl) {
        char buf[12];
        snprintf(buf, sizeof(buf), "CC %d", (int)settings_wrapper_speed_to_display(kmh));
        dash_label_set(s.cruise_lbl, buf);
    }
    refresh_banner();
}

static void sps_mode_text(uint8_t mode)
{
    if (!s.mode_pill || !s.mode_lbl) return;
    lv_obj_clear_flag(s.mode_pill, LV_OBJ_FLAG_HIDDEN);

    static const char *codes[] = { "E", "N", "S", "T" };
    const char *txt = (mode < 4) ? codes[mode] : "M";
    lv_color_t col = (mode == 0) ? SPS_GREEN
                   : (mode == 1) ? SPS_CYAN
                   : (mode == 2) ? SPS_RED
                                 : SPS_AMBER;
    dash_label_set(s.mode_lbl, txt);
    dash_set_text_color(s.mode_lbl, col, LV_PART_MAIN);
    lv_obj_set_style_border_color(s.mode_pill, col, LV_PART_MAIN);
}

static void sps_hide_mode_text(void)
{
    if (s.mode_pill) lv_obj_add_flag(s.mode_pill, LV_OBJ_FLAG_HIDDEN);
}

static void sps_cur_time(int hour, int minute, int second)
{
    (void)second;
    if (!s.clock_lbl) return;
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d:%02d", hour, minute);
    lv_obj_clear_flag(s.clock_lbl, LV_OBJ_FLAG_HIDDEN);
    dash_label_set(s.clock_lbl, buf);
}

static void sps_cur_time_hm(int hour, int minute)
{
    sps_cur_time(hour, minute, 0);
}

static void sps_hide_cur_time(void)
{
    if (s.clock_lbl) lv_obj_add_flag(s.clock_lbl, LV_OBJ_FLAG_HIDDEN);
}

static void sps_max_values(float max_speed_kmh, float max_power_kw)
{
    if (max_speed_kmh == 0.0f && max_power_kw == 0.0f &&
        (s_max_speed_kmh > 0.0f || s_max_power_kw > 0.0f)) {
        s_max_batt_a = 0.0f;
        s_min_volt_v = 0.0f;
    }
    s_max_speed_kmh = max_speed_kmh;
    s_max_power_kw  = max_power_kw;
    refresh_single_head_right_cards();
}

static void sps_music_text(const char *text)
{
    if (!s.song_lbl) return;
    if (text && text[0]) {
        dash_label_set(s.song_lbl, text);
        lv_obj_clear_flag(s.song_lbl, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s.song_lbl, LV_OBJ_FLAG_HIDDEN);
    }
}

static void sps_fps(int fps)
{
    if (!s.fps_lbl) return;
    if (!settings_wrapper_get_show_fps()) {
        lv_obj_add_flag(s.fps_lbl, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    char buf[16];
    snprintf(buf, sizeof(buf), "%d FPS", fps);
    lv_obj_clear_flag(s.fps_lbl, LV_OBJ_FLAG_HIDDEN);
    dash_label_set(s.fps_lbl, buf);
}

static void sps_navigation_icon(const uint8_t *img_data, uint32_t data_size,
                                uint16_t width, uint16_t height, lv_img_cf_t cf)
{
    if (!s.nav_box || !s.nav_img) return;
    if (!img_data || data_size == 0 || width == 0 || height == 0) {
        lv_obj_add_flag(s.nav_box, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    s.nav_dsc.header.always_zero = 0;
    s.nav_dsc.header.w           = width;
    s.nav_dsc.header.h           = height;
    s.nav_dsc.header.cf          = cf;
    s.nav_dsc.data_size          = data_size;
    s.nav_dsc.data               = img_data;
    lv_img_set_src(s.nav_img, &s.nav_dsc);
    lv_obj_clear_flag(s.nav_box, LV_OBJ_FLAG_HIDDEN);
}

static void sps_navigation_text(const char *text)
{
    if (!s.nav_box || !s.nav_lbl) return;
    if (text && text[0]) {
        dash_label_set(s.nav_lbl, text);
        lv_obj_clear_flag(s.nav_box, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s.nav_box, LV_OBJ_FLAG_HIDDEN);
    }
}

static void sps_brightness_gesture(bool enabled)
{
    if (!s.bright_slider) return;
    if (enabled) lv_obj_clear_flag(s.bright_slider, LV_OBJ_FLAG_HIDDEN);
    else         lv_obj_add_flag(s.bright_slider, LV_OBJ_FLAG_HIDDEN);
}

static void sps_units_changed(void)
{
    if (s.speed_unit) dash_label_set(s.speed_unit, settings_wrapper_speed_unit());
    refresh_single_head_right_cards();
}

/* ---- lifecycle ---------------------------------------------------------- */

static lv_obj_t *sps_create(void)
{
    memset(&s, 0, sizeof(s));
    s_last_batt_a   = 0.0f;
    s_last_motor_a  = 0.0f;
    s_have_motor_a  = false;
    s_last_volt_v   = 0.0f;
    s_last_fet_c    = NAN;
    s_last_mtr_c    = NAN;
    s_last_ah       = 0.0f;
    s_esc_connected = true;
    s_cruise_active = false;
    s_dual_mode     = false;

    lv_obj_t *scr = lv_obj_create(NULL);
    s.screen = scr;
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, SPS_BG, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_pad_all(scr, 0, LV_PART_MAIN);
    lv_obj_set_style_border_width(scr, 0, LV_PART_MAIN);

    /* ==================== TOP STATUS BAR (y=0..42) ======================= */
    s.mode_pill = lv_obj_create(scr);
    lv_obj_set_pos(s.mode_pill, 12, 8);
    lv_obj_set_size(s.mode_pill, 34, 26);
    lv_obj_clear_flag(s.mode_pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s.mode_pill, SPS_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s.mode_pill, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(s.mode_pill, SPS_CYAN, LV_PART_MAIN);
    lv_obj_set_style_border_width(s.mode_pill, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(s.mode_pill, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s.mode_pill, 0, LV_PART_MAIN);
    s.mode_lbl = mk_lbl(s.mode_pill, "N", &lv_font_Orbitron_SemiBold_18, SPS_CYAN,
                        0, 3, 32, LV_TEXT_ALIGN_CENTER);

    s.bt_img = lv_img_create(scr);
    lv_img_set_src(s.bt_img, &sps_icon_bt);
    lv_obj_set_pos(s.bt_img, 54, 11);
    lv_obj_set_style_img_recolor(s.bt_img, SPS_DIM, LV_PART_MAIN);
    lv_obj_set_style_img_recolor_opa(s.bt_img, LV_OPA_COVER, LV_PART_MAIN);

    /* Quick VESC & TRIPS buttons */
    lv_obj_t *vesc_btn = lv_obj_create(scr);
    lv_obj_set_pos(vesc_btn, 82, 8);
    lv_obj_set_size(vesc_btn, 58, 26);
    lv_obj_clear_flag(vesc_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(vesc_btn, SPS_CARD, LV_PART_MAIN);
    lv_obj_set_style_border_color(vesc_btn, SPS_BORDER, LV_PART_MAIN);
    lv_obj_set_style_border_width(vesc_btn, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(vesc_btn, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_all(vesc_btn, 0, LV_PART_MAIN);
    lv_obj_add_flag(vesc_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(vesc_btn, sps_vesc_cb, LV_EVENT_CLICKED, NULL);
    (void)mk_lbl(vesc_btn, "VESC", &lv_font_Orbitron_SemiBold_12, SPS_MUTED,
                 0, 6, 56, LV_TEXT_ALIGN_CENTER);

    lv_obj_t *trips_btn = lv_obj_create(scr);
    lv_obj_set_pos(trips_btn, 146, 8);
    lv_obj_set_size(trips_btn, 64, 26);
    lv_obj_clear_flag(trips_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(trips_btn, SPS_CARD, LV_PART_MAIN);
    lv_obj_set_style_border_color(trips_btn, SPS_BORDER, LV_PART_MAIN);
    lv_obj_set_style_border_width(trips_btn, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(trips_btn, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_all(trips_btn, 0, LV_PART_MAIN);
    lv_obj_add_flag(trips_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(trips_btn, sps_stats_cb, LV_EVENT_CLICKED, NULL);
    (void)mk_lbl(trips_btn, "TRIPS", &lv_font_Orbitron_SemiBold_12, SPS_MUTED,
                 0, 6, 62, LV_TEXT_ALIGN_CENTER);

    /* Cruise pill (hidden until active) */
    s.cruise_pill = lv_obj_create(scr);
    lv_obj_set_pos(s.cruise_pill, 216, 8);
    lv_obj_set_size(s.cruise_pill, 66, 26);
    lv_obj_clear_flag(s.cruise_pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s.cruise_pill, lv_color_hex(0x082032), LV_PART_MAIN);
    lv_obj_set_style_border_color(s.cruise_pill, SPS_CYAN, LV_PART_MAIN);
    lv_obj_set_style_border_width(s.cruise_pill, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(s.cruise_pill, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s.cruise_pill, 0, LV_PART_MAIN);
    s.cruise_lbl = mk_lbl(s.cruise_pill, "CC", &lv_font_Orbitron_SemiBold_12, SPS_CYAN,
                          0, 6, 64, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(s.cruise_pill, LV_OBJ_FLAG_HIDDEN);

    /* Current time (synced from phone BLE or RTC; hidden by hide_cur_time() when absent) */
    s.clock_lbl = mk_lbl(scr, "14:32", &lv_font_Orbitron_SemiBold_18, SPS_WHITE,
                         286, 11, 82, LV_TEXT_ALIGN_CENTER);

    /* RANGE + VOLTAGE + BATTERY % + BATTERY BAR */
    (void)mk_lbl(scr, "RNG", &lv_font_Orbitron_SemiBold_12, SPS_MUTED,
                 372, 15, 42, LV_TEXT_ALIGN_RIGHT);
    s.range_val = mk_lbl(scr, "-- km", &lv_font_Orbitron_SemiBold_18, SPS_WHITE,
                         418, 11, 88, LV_TEXT_ALIGN_LEFT);

    s.volt_val = mk_lbl(scr, "--.- V", &lv_font_Orbitron_SemiBold_18, SPS_WHITE,
                        508, 11, 96, LV_TEXT_ALIGN_RIGHT);
    dashboard_voltage_attach_reveal(s.volt_val);

    s.batt_pct = mk_lbl(scr, "--%", &lv_font_Orbitron_SemiBold_18, SPS_GREEN,
                        608, 11, 66, LV_TEXT_ALIGN_RIGHT);
    bms_screen_attach_percent(s.batt_pct);

    /* Battery bar shell + nub */
    s.batt_bar = lv_bar_create(scr);
    lv_obj_set_pos(s.batt_bar, 680, 13);
    lv_obj_set_size(s.batt_bar, 48, 16);
    lv_bar_set_range(s.batt_bar, 0, 100);
    lv_bar_set_value(s.batt_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s.batt_bar, SPS_TRACK, LV_PART_MAIN);
    lv_obj_set_style_border_color(s.batt_bar, SPS_BORDER_HI, LV_PART_MAIN);
    lv_obj_set_style_border_width(s.batt_bar, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(s.batt_bar, 3, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s.batt_bar, 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s.batt_bar, SPS_GREEN, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s.batt_bar, 1, LV_PART_INDICATOR);

    lv_obj_t *nub = lv_obj_create(scr);
    lv_obj_set_pos(nub, 729, 17);
    lv_obj_set_size(nub, 3, 8);
    lv_obj_set_style_bg_color(nub, SPS_BORDER_HI, LV_PART_MAIN);
    lv_obj_set_style_border_width(nub, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(nub, 1, LV_PART_MAIN);

    /* Settings gear button */
    lv_obj_t *set_btn = lv_obj_create(scr);
    lv_obj_set_pos(set_btn, 744, 6);
    lv_obj_set_size(set_btn, 44, 30);
    lv_obj_clear_flag(set_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(set_btn, SPS_CARD, LV_PART_MAIN);
    lv_obj_set_style_border_color(set_btn, SPS_BORDER, LV_PART_MAIN);
    lv_obj_set_style_border_width(set_btn, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(set_btn, 5, LV_PART_MAIN);
    lv_obj_set_style_pad_all(set_btn, 0, LV_PART_MAIN);
    lv_obj_add_flag(set_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(set_btn, sps_settings_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *set_ico = lv_img_create(set_btn);
    lv_img_set_src(set_ico, &sps_icon_system);
    lv_obj_set_style_img_recolor(set_ico, SPS_WHITE, LV_PART_MAIN);
    lv_obj_set_style_img_recolor_opa(set_ico, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_center(set_ico);

    mk_hline(scr, 0, 42, 800, SPS_BORDER);

    /* ==================== LEFT COLUMN (REAR / DRIVE) ===================== */
    s.left_hdr = mk_lbl(scr, "DRIVE", &lv_font_Orbitron_SemiBold_12, SPS_WHITE,
                        12, 50, 126, LV_TEXT_ALIGN_LEFT);
    mk_hline(scr, 12, 68, 126, SPS_BORDER_HI);

    s.l_ph   = mk_card(scr, 12,  76, 126, 92, "PH A",    LV_TEXT_ALIGN_LEFT);
    s.l_bat  = mk_card(scr, 12, 176, 126, 92, "BAT A",   LV_TEXT_ALIGN_LEFT);
    s.l_ctrl = mk_card(scr, 12, 276, 126, 92, "CTRL °C", LV_TEXT_ALIGN_LEFT);
    s.l_mtr  = mk_card(scr, 12, 376, 126, 92, "MTR °C",  LV_TEXT_ALIGN_LEFT);

    /* ==================== TWIN VERTICAL LOAD BARS ======================== */
    s.l_status = mk_lbl(scr, "OK", &lv_font_Orbitron_SemiBold_12, SPS_GREEN,
                        144, 50, 40, LV_TEXT_ALIGN_CENTER);
    s.l_bar    = mk_vbar(scr, 152, 76, 24, 392);

    s.r_status = mk_lbl(scr, "OK", &lv_font_Orbitron_SemiBold_12, SPS_GREEN,
                        616, 50, 40, LV_TEXT_ALIGN_CENTER);
    s.r_bar    = mk_vbar(scr, 624, 76, 24, 392);

    /* ==================== RIGHT COLUMN (FRONT / PEAK) ==================== */
    s.right_hdr = mk_lbl(scr, "PEAK", &lv_font_Orbitron_SemiBold_12, SPS_WHITE,
                         662, 50, 126, LV_TEXT_ALIGN_RIGHT);
    mk_hline(scr, 662, 68, 126, SPS_BORDER_HI);

    s.r_c0 = mk_card(scr, 662,  76, 126, 92, "MAX SPD", LV_TEXT_ALIGN_RIGHT);
    s.r_c1 = mk_card(scr, 662, 176, 126, 92, "MAX KW",  LV_TEXT_ALIGN_RIGHT);
    s.r_c2 = mk_card(scr, 662, 276, 126, 92, "MAX A",   LV_TEXT_ALIGN_RIGHT);
    s.r_c3 = mk_card(scr, 662, 376, 126, 92, "MIN V",   LV_TEXT_ALIGN_RIGHT);

    /* ==================== CENTER HERO STAGE ============================== */
    /* Dynamic top banner (REGEN / STOP / OVERHEAT / CRUISE) */
    s.banner = lv_obj_create(scr);
    lv_obj_set_pos(s.banner, 198, 50);
    lv_obj_set_size(s.banner, 404, 28);
    lv_obj_clear_flag(s.banner, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s.banner, SPS_GREEN_BG, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s.banner, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(s.banner, SPS_GREEN, LV_PART_MAIN);
    lv_obj_set_style_border_width(s.banner, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(s.banner, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s.banner, 0, LV_PART_MAIN);

    s.banner_tag = mk_lbl(s.banner, "OK", &lv_font_Orbitron_SemiBold_12, SPS_BG,
                          4, 3, 52, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_style_bg_color(s.banner_tag, SPS_GREEN, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s.banner_tag, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s.banner_tag, 3, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(s.banner_tag, 3, LV_PART_MAIN);

    s.banner_txt = mk_lbl(s.banner, "REGEN", &lv_font_Orbitron_SemiBold_12, SPS_GREEN,
                          64, 6, 330, LV_TEXT_ALIGN_LEFT);
    lv_obj_add_flag(s.banner, LV_OBJ_FLAG_HIDDEN);

    /* Hero Speed Readout */
    s.speed_lbl  = mk_lbl(scr, "0", &lv_font_Orbitron_Bold_120, SPS_WHITE,
                          190, 92, 420, LV_TEXT_ALIGN_CENTER);
    s.speed_unit = mk_lbl(scr, settings_wrapper_speed_unit(),
                          &lv_font_Orbitron_SemiBold_12, SPS_MUTED,
                          190, 224, 420, LV_TEXT_ALIGN_CENTER);

    /* Power Box + Integrated Horizontal Bar */
    s.power_box = lv_obj_create(scr);
    lv_obj_set_pos(s.power_box, 214, 248);
    lv_obj_set_size(s.power_box, 372, 62);
    lv_obj_clear_flag(s.power_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s.power_box, SPS_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s.power_box, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(s.power_box, SPS_BORDER_HI, LV_PART_MAIN);
    lv_obj_set_style_border_width(s.power_box, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(s.power_box, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s.power_box, 0, LV_PART_MAIN);

    s.power_lbl = mk_lbl(s.power_box, "+ 0.0 kW", &lv_font_Orbitron_Bold_26, SPS_WHITE,
                         10, 8, 352, LV_TEXT_ALIGN_CENTER);

    s.power_bar = lv_bar_create(s.power_box);
    lv_obj_set_pos(s.power_bar, 14, 44);
    lv_obj_set_size(s.power_bar, 344, 8);
    lv_bar_set_range(s.power_bar, 0, 100);
    lv_bar_set_value(s.power_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s.power_bar, SPS_TRACK, LV_PART_MAIN);
    lv_obj_set_style_radius(s.power_bar, 3, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s.power_bar, SPS_WHITE, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s.power_bar, 3, LV_PART_INDICATOR);

    /* Bottom 2x2 Trip / Time / Used / Odo grid (tap -> Trip Statistics) */
    lv_obj_t *trip_box = lv_obj_create(scr);
    lv_obj_set_pos(trip_box, 198, 322);
    lv_obj_set_size(trip_box, 404, 82);
    lv_obj_clear_flag(trip_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(trip_box, SPS_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(trip_box, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(trip_box, SPS_BORDER, LV_PART_MAIN);
    lv_obj_set_style_border_width(trip_box, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(trip_box, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_all(trip_box, 0, LV_PART_MAIN);
    lv_obj_add_flag(trip_box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(trip_box, sps_stats_cb, LV_EVENT_CLICKED, NULL);

    /* Subtle crosshairs inside trip grid */
    mk_hline(trip_box, 8, 40, 388, SPS_BORDER);
    lv_obj_t *vdiv = lv_obj_create(trip_box);
    lv_obj_set_pos(vdiv, 201, 6);
    lv_obj_set_size(vdiv, 1, 68);
    lv_obj_set_style_bg_color(vdiv, SPS_BORDER, LV_PART_MAIN);
    lv_obj_set_style_border_width(vdiv, 0, LV_PART_MAIN);

    (void)mk_lbl(trip_box, "TRIP", &lv_font_Orbitron_SemiBold_12, SPS_MUTED, 12, 13, 52, LV_TEXT_ALIGN_LEFT);
    s.trip_val = mk_lbl(trip_box, "0.0 km", &lv_font_Orbitron_SemiBold_18, SPS_WHITE, 64, 9, 128, LV_TEXT_ALIGN_RIGHT);

    (void)mk_lbl(trip_box, "TIME", &lv_font_Orbitron_SemiBold_12, SPS_MUTED, 212, 13, 52, LV_TEXT_ALIGN_LEFT);
    s.time_val = mk_lbl(trip_box, "0 min", &lv_font_Orbitron_SemiBold_18, SPS_WHITE, 264, 9, 128, LV_TEXT_ALIGN_RIGHT);

    (void)mk_lbl(trip_box, "REM", &lv_font_Orbitron_SemiBold_12, SPS_MUTED, 12, 53, 52, LV_TEXT_ALIGN_LEFT);
    s.used_val = mk_lbl(trip_box, "0.0 Ah", &lv_font_Orbitron_SemiBold_18, SPS_WHITE, 64, 49, 128, LV_TEXT_ALIGN_RIGHT);

    (void)mk_lbl(trip_box, "ODO", &lv_font_Orbitron_SemiBold_12, SPS_MUTED, 212, 53, 52, LV_TEXT_ALIGN_LEFT);
    s.odo_val  = mk_lbl(trip_box, "0 km", &lv_font_Orbitron_SemiBold_18, SPS_WHITE, 264, 49, 128, LV_TEXT_ALIGN_RIGHT);

    /* Compact bottom Music tile attach point (matches video 00:49 bottom bar) */
    s.music_tile = lv_obj_create(scr);
    lv_obj_set_pos(s.music_tile, 198, 412);
    lv_obj_set_size(s.music_tile, 404, 56);
    lv_obj_clear_flag(s.music_tile, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s.music_tile, SPS_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s.music_tile, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(s.music_tile, SPS_BORDER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s.music_tile, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(s.music_tile, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s.music_tile, 0, LV_PART_MAIN);

    s.song_lbl = mk_lbl(s.music_tile, "", &lv_font_Orbitron_SemiBold_14, SPS_MUTED,
                        12, 18, 380, LV_TEXT_ALIGN_CENTER);
    lv_label_set_long_mode(s.song_lbl, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_add_flag(s.song_lbl, LV_OBJ_FLAG_HIDDEN);

    /* Turn-by-turn navigation overlay (sits over bottom slot when nav is active) */
    s.nav_box = lv_obj_create(scr);
    lv_obj_set_pos(s.nav_box, 198, 412);
    lv_obj_set_size(s.nav_box, 404, 56);
    lv_obj_clear_flag(s.nav_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s.nav_box, SPS_CARD_HI, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s.nav_box, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(s.nav_box, SPS_CYAN, LV_PART_MAIN);
    lv_obj_set_style_border_width(s.nav_box, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(s.nav_box, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s.nav_box, 0, LV_PART_MAIN);

    s.nav_img = lv_img_create(s.nav_box);
    lv_obj_set_pos(s.nav_img, 10, 6);
    s.nav_lbl = mk_lbl(s.nav_box, "", &lv_font_Orbitron_SemiBold_16, SPS_WHITE,
                       64, 16, 328, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(s.nav_lbl, LV_LABEL_LONG_DOT);
    lv_obj_add_flag(s.nav_box, LV_OBJ_FLAG_HIDDEN);

    /* Optional FPS readout (top-right corner of center stage, shown when Settings -> Show FPS is ON) */
    s.fps_lbl = mk_lbl(scr, "", &lv_font_Orbitron_SemiBold_12, SPS_MUTED,
                       520, 84, 82, LV_TEXT_ALIGN_RIGHT);
    lv_obj_add_flag(s.fps_lbl, LV_OBJ_FLAG_HIDDEN);

    /* Invisible brightness drag slider over the center speed stage (toggled by Settings) */
    s.bright_slider = lv_slider_create(scr);
    lv_obj_set_pos(s.bright_slider, 198, 86);
    lv_obj_set_size(s.bright_slider, 404, 160);
    lv_slider_set_range(s.bright_slider, 5, 100);
    lv_slider_set_value(s.bright_slider, settings_wrapper_get_brightness(), LV_ANIM_OFF);
    lv_obj_set_style_bg_opa(s.bright_slider, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s.bright_slider, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s.bright_slider, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_border_width(s.bright_slider, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(s.bright_slider, sps_bright_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);
    if (!settings_wrapper_get_brightness_gesture_enabled()) {
        lv_obj_add_flag(s.bright_slider, LV_OBJ_FLAG_HIDDEN);
    }

    sps_units_changed();
    refresh_single_head_right_cards();
    return scr;
}

static void sps_destroy(void)
{
    memset(&s, 0, sizeof(s));
    s_last_batt_a   = 0.0f;
    s_last_motor_a  = 0.0f;
    s_have_motor_a  = false;
    s_last_volt_v   = 0.0f;
    s_esc_connected = true;
    s_cruise_active = false;
    s_dual_mode     = false;
}

static lv_obj_t *sps_music_tile(void)
{
    return s.music_tile;
}

static const dashboard_theme_ops_t sps_ops = {
    .speed                 = sps_speed,
    .current               = sps_current,
    .motor_current         = sps_motor_current,
    .battery_proc          = sps_battery_proc,
    .battery_voltage       = sps_battery_voltage,
    .temp_fet              = sps_temp_fet,
    .temp_motor            = sps_temp_motor,
    .trip                  = sps_trip,
    .range                 = sps_range,
    .odometer              = sps_odometer,
    .amp_hours             = sps_amp_hours,
    .uptime                = sps_uptime,
    .fps                   = sps_fps,
    .ble_status            = sps_ble_status,
    .esc_connection_status = sps_esc_connection_status,
    .cruise_control_status = sps_cruise_control_status,
    .cruise_speed          = sps_cruise_speed,
    .mode_text             = sps_mode_text,
    .hide_mode_text        = sps_hide_mode_text,
    .cur_time              = sps_cur_time,
    .cur_time_hm           = sps_cur_time_hm,
    .hide_cur_time         = sps_hide_cur_time,
    .navigation_icon       = sps_navigation_icon,
    .navigation_text       = sps_navigation_text,
    .music_text            = sps_music_text,
    .max_values            = sps_max_values,
    .units_changed         = sps_units_changed,
    .brightness_gesture    = sps_brightness_gesture,
};

static const dashboard_theme_t sps_theme = {
    .id         = "sps_hud",
    .name       = "SPS HUD",
    .create     = sps_create,
    .destroy    = sps_destroy,
    .music_tile = sps_music_tile,
    .ops        = &sps_ops,
};

void theme_sps_hud_register(void)
{
    dashboard_theme_register(&sps_theme);
}
