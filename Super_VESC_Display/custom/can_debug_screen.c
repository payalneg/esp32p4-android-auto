/*
 * CAN bus debug screen (show_can_debug).
 *
 * A small live monitor for the CAN side of the VESC link, reached from
 * Settings -> VESC link -> CAN bus scan -> "CAN debug":
 *
 *   - TWAI state / bitrate / own controller id;
 *   - error counters: bus errors, TX/RX error counters, failed transmissions,
 *     arbitration-lost, RX missed/overrun and completed bus-off recoveries;
 *   - the last frames seen on the wire (TX = sent by us, RX = received),
 *     newest first, with the extended CAN id, DLC and raw bytes. The id is
 *     VESC-CAN's [packet type << 8 | node], so it shows both where a frame
 *     is going and what kind of frame it is. Inter-frame time is included.
 *
 * The frame log lives in components/vesc_can/comm_can.c (a ring of the last
 * CAN_FRAME_LOG_SIZE frames); this screen only reads snapshots every 250 ms.
 */
#include "lvgl.h"
#include "ui_geom.h"
#include "custom.h"

extern lv_ui guider_ui;

#if defined(LV_REALDEVICE) || defined(LV_SIMSHIM)

#include "vesc_can/comm_can.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define COL_BG      0x07090A
#define COL_PANEL   0x12181C
#define COL_LOG     0x0B1014
#define COL_BTN     0x2a3440
#define COL_ACCENT  0xB6FF2E
#define COL_CYAN    0x00a9ff
#define COL_RED     0xFF3B30
#define COL_AMBER   0xFFA500
#define COL_TEXT    0xFFFFFF
#define COL_DIM     0x8A9499

#define DEBUG_FRAMES_SHOWN 16

static lv_obj_t   *s_screen;
static lv_timer_t *s_timer;
static bool        s_alive;

static lv_obj_t *s_state_lbl;
static lv_obj_t *s_err1_lbl;
static lv_obj_t *s_err2_lbl;
static lv_obj_t *s_frames_cnt_lbl;
static lv_obj_t *s_frame_lbl;
static char      s_last_frames[2048];

static void back_cb(lv_event_t *e)
{
    (void)e;
    show_vesc_link_settings();
}

static void screen_unloaded_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_SCREEN_UNLOADED) return;
    s_alive = false;
    if (s_timer) { lv_timer_del(s_timer); s_timer = NULL; }
    if (s_screen) { lv_obj_del_async(s_screen); s_screen = NULL; }
    s_state_lbl = NULL;
    s_err1_lbl = NULL;
    s_err2_lbl = NULL;
    s_frames_cnt_lbl = NULL;
    s_frame_lbl = NULL;
}

static const char *state_text(uint8_t st)
{
    switch (st) {
    case 0:  return "stopped";
    case 1:  return "running";
    case 2:  return "BUS-OFF";
    case 3:  return "recovering";
    default: return "?";
    }
}

static void format_frames(char *buf, size_t sz)
{
    can_frame_t frames[DEBUG_FRAMES_SHOWN];
    size_t n = comm_can_log_read(frames, DEBUG_FRAMES_SHOWN);
    if (n == 0) {
        snprintf(buf, sz, "No frames captured yet.");
        return;
    }

    size_t off = 0;
    for (int i = (int)n - 1; i >= 0 && off + 96 < sz; i--) {
        const can_frame_t *f = &frames[i];
        uint32_t dt_ms = 0;
        if (i > 0 && frames[i].ms >= frames[i - 1].ms) {
            dt_ms = frames[i].ms - frames[i - 1].ms;
        }
        int w = snprintf(buf + off, sz - off, "+%4lums %s %08lX %u:",
                         (unsigned long)dt_ms, f->tx ? "TX" : "RX",
                         (unsigned long)f->id, (unsigned)f->dlc);
        if (w < 0) break;
        off += (size_t)w;
        uint8_t dlc = f->dlc > 8 ? 8 : f->dlc;
        for (uint8_t b = 0; b < dlc && off + 8 < sz; b++) {
            w = snprintf(buf + off, sz - off, " %02X", f->data[b]);
            if (w < 0) break;
            off += (size_t)w;
        }
        if (f->rtr && off + 8 < sz) {
            w = snprintf(buf + off, sz - off, " RTR");
            if (w > 0) off += (size_t)w;
        }
        if (off + 2 < sz) {
            buf[off++] = '\n';
            buf[off] = '\0';
        }
    }
}

static void update_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_alive) return;

    can_bus_stats_t st;
    comm_can_get_stats(&st);

    if (s_state_lbl) {
        char b[80];
        const char *stx = st.running ? state_text(st.state) : "driver off";
        snprintf(b, sizeof b, "CAN %u kbps | own ID %u | %s",
                 (unsigned)st.speed_kbps, (unsigned)st.controller_id, stx);
        lv_label_set_text(s_state_lbl, b);
        uint32_t col = COL_DIM;
        if (!st.running) col = COL_AMBER;
        else if (st.state == 1) col = COL_ACCENT;
        else if (st.state == 2) col = COL_RED;
        else col = COL_AMBER;
        lv_obj_set_style_text_color(s_state_lbl, lv_color_hex(col), 0);
    }

    if (s_err1_lbl) {
        char b[96];
        snprintf(b, sizeof b,
                 "Errors: bus %lu | txerr %lu | rxerr %lu | recov %lu",
                 (unsigned long)st.bus_errors,
                 (unsigned long)st.tx_error_counter,
                 (unsigned long)st.rx_error_counter,
                 (unsigned long)st.recoveries);
        lv_label_set_text(s_err1_lbl, b);
        uint32_t col = (st.bus_errors || st.recoveries) ? COL_AMBER : COL_ACCENT;
        lv_obj_set_style_text_color(s_err1_lbl, lv_color_hex(col), 0);
    }

    if (s_err2_lbl) {
        char b[96];
        snprintf(b, sizeof b,
                 "Failed %lu | arblost %lu | missed %lu | overrun %lu",
                 (unsigned long)st.tx_failed,
                 (unsigned long)st.arb_lost,
                 (unsigned long)st.rx_missed,
                 (unsigned long)st.rx_overrun);
        lv_label_set_text(s_err2_lbl, b);
    }

    if (s_frames_cnt_lbl) {
        char b[64];
        snprintf(b, sizeof b, "Frames: RX %lu | TX %lu",
                 (unsigned long)st.rx_frames, (unsigned long)st.tx_frames);
        lv_label_set_text(s_frames_cnt_lbl, b);
    }

    if (s_frame_lbl) {
        static char buf[2048];
        format_frames(buf, sizeof buf);
        if (strcmp(buf, s_last_frames) != 0) {
            snprintf(s_last_frames, sizeof s_last_frames, "%s", buf);
            lv_label_set_text(s_frame_lbl, buf);
        }
    }
}

void show_can_debug(void)
{
    if (s_screen) return;

    s_screen = lv_obj_create(NULL);
    lv_obj_set_size(s_screen, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(s_screen, 255, 0);
    lv_obj_set_style_text_font(s_screen, &lv_font_Orbitron_SemiBold_14, 0);
    lv_obj_clear_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *back = lv_btn_create(s_screen);
    lv_obj_set_pos(back, 8, 8);
    lv_obj_set_size(back, 90, 40);
    lv_obj_set_style_bg_color(back, lv_color_hex(COL_BTN), 0);
    lv_obj_set_style_radius(back, 6, 0);
    lv_obj_t *bl = lv_label_create(back);
    lv_label_set_text(bl, "Back");
    lv_obj_center(bl);
    lv_obj_add_event_cb(back, back_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = lv_label_create(s_screen);
    lv_label_set_text(title, "CAN debug");
    lv_obj_set_pos(title, 110, 16);
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, UI_FONT_MENU, 0);

    lv_obj_t *panel = lv_obj_create(s_screen);
    lv_obj_set_pos(panel, 8, 56);
    lv_obj_set_size(panel, UI_W - 16, UI_H - 64);
    lv_obj_set_style_bg_color(panel, lv_color_hex(COL_PANEL), 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_radius(panel, 6, 0);
    lv_obj_set_style_pad_all(panel, 8, 0);
    lv_obj_set_style_pad_row(panel, 2, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);

    s_state_lbl = lv_label_create(panel);
    lv_obj_set_width(s_state_lbl, lv_pct(100));
    lv_label_set_text(s_state_lbl, "CAN --");
    lv_obj_set_style_text_font(s_state_lbl, &lv_font_Orbitron_SemiBold_12, 0);
    lv_obj_set_style_text_color(s_state_lbl, lv_color_hex(COL_DIM), 0);

    s_err1_lbl = lv_label_create(panel);
    lv_obj_set_width(s_err1_lbl, lv_pct(100));
    lv_label_set_text(s_err1_lbl, "Errors: --");
    lv_obj_set_style_text_font(s_err1_lbl, &lv_font_Orbitron_SemiBold_12, 0);
    lv_obj_set_style_text_color(s_err1_lbl, lv_color_hex(COL_DIM), 0);

    s_err2_lbl = lv_label_create(panel);
    lv_obj_set_width(s_err2_lbl, lv_pct(100));
    lv_label_set_text(s_err2_lbl, "Failed --");
    lv_obj_set_style_text_font(s_err2_lbl, &lv_font_Orbitron_SemiBold_12, 0);
    lv_obj_set_style_text_color(s_err2_lbl, lv_color_hex(COL_DIM), 0);

    s_frames_cnt_lbl = lv_label_create(panel);
    lv_obj_set_width(s_frames_cnt_lbl, lv_pct(100));
    lv_label_set_text(s_frames_cnt_lbl, "Frames: --");
    lv_obj_set_style_text_font(s_frames_cnt_lbl, &lv_font_Orbitron_SemiBold_12, 0);
    lv_obj_set_style_text_color(s_frames_cnt_lbl, lv_color_hex(COL_TEXT), 0);

    lv_obj_t *hdr = lv_label_create(panel);
    lv_label_set_text(hdr, "Traffic (newest first)");
    lv_obj_set_style_text_font(hdr, &lv_font_Orbitron_SemiBold_12, 0);
    lv_obj_set_style_text_color(hdr, lv_color_hex(COL_ACCENT), 0);
    lv_obj_set_style_pad_top(hdr, 4, 0);

    lv_obj_t *legend = lv_label_create(panel);
    lv_obj_set_width(legend, lv_pct(100));
    lv_label_set_long_mode(legend, LV_LABEL_LONG_DOT);
    lv_label_set_text(legend,
                      "id = [packet type << 8 | node], node = low byte");
    lv_obj_set_style_text_font(legend, &lv_font_Orbitron_SemiBold_12, 0);
    lv_obj_set_style_text_color(legend, lv_color_hex(COL_DIM), 0);

    lv_obj_t *box = lv_obj_create(panel);
    lv_obj_set_width(box, lv_pct(100));
    lv_obj_set_flex_grow(box, 1);
    lv_obj_set_style_bg_color(box, lv_color_hex(COL_LOG), 0);
    lv_obj_set_style_bg_opa(box, 255, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_radius(box, 4, 0);
    lv_obj_set_style_pad_all(box, 4, 0);
    lv_obj_set_scroll_dir(box, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(box, LV_SCROLLBAR_MODE_AUTO);

    s_frame_lbl = lv_label_create(box);
    lv_obj_set_width(s_frame_lbl, lv_pct(100));
    lv_label_set_long_mode(s_frame_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_frame_lbl, &lv_font_Orbitron_SemiBold_12, 0);
    lv_obj_set_style_text_color(s_frame_lbl, lv_color_hex(COL_TEXT), 0);
    lv_label_set_text(s_frame_lbl, "No frames captured yet.");

    lv_obj_add_event_cb(s_screen, screen_unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
    s_alive = true;
    s_last_frames[0] = '\0';

    s_timer = lv_timer_create(update_cb, 250, NULL);
    update_cb(s_timer);

    lv_scr_load_anim(s_screen, LV_SCR_LOAD_ANIM_MOVE_LEFT, 200, 0, false);
}

#else  /* !LV_REALDEVICE && !LV_SIMSHIM — desktop simulator stub */

void show_can_debug(void)
{
    /* Nothing to show without the firmware's CAN backend. */
}

#endif
