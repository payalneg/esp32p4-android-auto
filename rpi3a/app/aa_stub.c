#include "aa_stub.h"
#include "rpi_aa_bt.h"
#include "rpi_aa_server.h"
#include "rpi_fbdev.h"
#include "touch_input.h"
#include "lvgl/lvgl.h"

extern touch_mode_t rpi_touch_get_mode(void);

#include <stdio.h>

static lv_obj_t *s_overlay = NULL;
static lv_obj_t *s_status_lbl = NULL;

static void back_btn_cb(lv_event_t *e)
{
    (void)e;
    aa_stub_show(false);
}

void aa_stub_init(void)
{
    if (s_overlay) return;

    s_overlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_overlay);
    lv_obj_set_size(s_overlay, LV_HOR_RES_MAX, LV_VER_RES_MAX);
    lv_obj_set_pos(s_overlay, 0, 0);
    lv_obj_set_style_bg_color(s_overlay, lv_color_hex(0x09111E), 0);
    lv_obj_set_style_bg_opa(s_overlay, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);

    /* Central card */
    lv_obj_t *card = lv_obj_create(s_overlay);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 640, 320);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_hex(0x132033), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 24, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0x2A4365), 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(card, 18, 0);
    lv_obj_set_style_pad_all(card, 28, 0);

    lv_obj_t *badge = lv_label_create(card);
    lv_label_set_text(badge, "ANDROID AUTO  •  WIRELESS");
    lv_obj_set_style_text_font(badge, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(badge, lv_color_hex(0x5DF0C0), 0);

    lv_obj_t *title = lv_label_create(card);
    lv_label_set_text(title, "Raspberry Pi 3 Model A+");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xF2F7FF), 0);

    s_status_lbl = lv_label_create(card);
    lv_label_set_text(s_status_lbl, rpi_aa_server_status());
    lv_obj_set_style_text_font(s_status_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(0x9CAEC6), 0);
    lv_obj_set_style_text_align(s_status_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_status_lbl, 560);
    lv_label_set_long_mode(s_status_lbl, LV_LABEL_LONG_WRAP);

    lv_obj_t *btn = lv_btn_create(card);
    lv_obj_set_size(btn, 280, 56);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x2563EB), 0);
    lv_obj_set_style_radius(btn, 14, 0);
    lv_obj_add_event_cb(btn, back_btn_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *btn_lbl = lv_label_create(btn);
    lv_label_set_text(btn_lbl, "Back to VESC Dashboard");
    lv_obj_set_style_text_font(btn_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(btn_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(btn_lbl);
}

static void update_status_text(void)
{
    if (!s_status_lbl) return;
    char buf[340];
    snprintf(buf, sizeof(buf), "%s\n%s", rpi_aa_server_status(), rpi_aa_bt_status());
    lv_label_set_text(s_status_lbl, buf);
}

void aa_stub_show(bool show)
{
    if (!s_overlay) return;
    if (show) {
        update_status_text();
        lv_obj_clear_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_overlay);
        fprintf(stderr, "aa_stub: shown\n");
    } else {
        lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
        fprintf(stderr, "aa_stub: hidden\n");
    }
}

bool aa_stub_is_visible(void)
{
    return s_overlay && !lv_obj_has_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
}

void aa_stub_toggle(void)
{
    if (rpi_aa_server_is_connected()) {
        /* Live AA session: 3-finger tap toggles between AA video and VESC dashboard */
        if (rpi_touch_get_mode() == TOUCH_MODE_AA) {
            touch_input_set_mode(TOUCH_MODE_LVGL);
            rpi_fbdev_set_video_active(false);
            lv_obj_invalidate(lv_scr_act());
            fprintf(stderr, "aa_stub: switched to VESC dashboard\n");
        } else {
            aa_stub_show(false);
            rpi_fbdev_set_video_active(true);
            touch_input_set_mode(TOUCH_MODE_AA);
            fprintf(stderr, "aa_stub: switched to live Android Auto video\n");
        }
        return;
    }
    aa_stub_show(!aa_stub_is_visible());
}
