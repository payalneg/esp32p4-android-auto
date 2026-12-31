#include "idle_screen.h"

#include <stdbool.h>
#include <stdio.h>

#include "aa_reconnect.h"
#include "pal_err.h"
#include "pal_log.h"
#include "pal_ui.h"
#include "lvgl.h"

static const char *TAG = "idle_screen";

static lv_obj_t *s_root;
static lv_obj_t *s_title;
static lv_obj_t *s_subtitle;
static lv_obj_t *s_btn_row;
static lv_obj_t *s_connect_btn;
static lv_obj_t *s_pair_btn;
static lv_obj_t *s_pair_lbl;
static lv_obj_t *s_forget_btn;

__attribute__((weak)) void aa_pair_toggle(void) { }
__attribute__((weak)) bool aa_forget_phone_supported(void) { return false; }
__attribute__((weak)) void aa_forget_phone(void) { }
static lv_obj_t *s_info;
static char      s_line1[40];
static char      s_line2[80];
static char      s_info_txt[80];
static uint32_t  s_title_color = 0xffffff;
static bool      s_initialized;

/* Apply the cached strings + colour. Caller holds the display lock. */
static void apply_cached(void)
{
    lv_label_set_text(s_title, s_line1);
    lv_obj_set_style_text_color(s_title, lv_color_hex(s_title_color), 0);
    lv_label_set_text(s_subtitle, s_line2);
    lv_label_set_text(s_info, s_info_txt);
}

static void (*info_clicked)(void);
static void info_cb(lv_event_t *event) {
    (void)event;
    if (info_clicked) info_clicked();
}
void idle_screen_on_info(void (*cb)(void)) { info_clicked=cb; }

static void connect_btn_cb(lv_event_t *e)
{
    (void)e;
    PAL_LOGI(TAG, "Connect button tapped — restarting the AA link");
    aa_reconnect_manual();
}

static void pair_btn_cb(lv_event_t *e)
{
    (void)e;
    PAL_LOGI(TAG, "Pair button tapped — toggling AA BT discoverable/advertising");
    aa_pair_toggle();
}

static void forget_btn_cb(lv_event_t *e)
{
    (void)e;
    aa_forget_phone();
}

esp_err_t idle_screen_init(void)
{
    if (s_initialized) {
        return PAL_OK;
    }
    if (!pal_ui_lock(1000)) {
        PAL_LOGE(TAG, "lvgl lock timeout");
        return PAL_FAIL;
    }

    s_root = lv_obj_create(lv_scr_act());
    lv_obj_set_size(s_root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_root, lv_color_hex(0x0a0a0a), 0);
    lv_obj_set_style_pad_all(s_root, 24, 0);
    lv_obj_set_flex_flow(s_root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_root, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_root, 20, 0);
    lv_obj_clear_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);

    s_title = lv_label_create(s_root);
    lv_label_set_text(s_title, "");
    lv_obj_set_style_text_color(s_title, lv_color_white(), 0);
    lv_obj_set_style_text_font(s_title, &lv_font_montserrat_32, 0);

    s_subtitle = lv_label_create(s_root);
    lv_label_set_text(s_subtitle, "");
    lv_obj_set_style_text_color(s_subtitle, lv_color_hex(0xa0a0a0), 0);

    /* AP / IP / port reference line — dimmer than the step detail above. */
    s_info = lv_label_create(s_root);
    lv_label_set_text(s_info, "");
    lv_obj_add_flag(s_info, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_info, 10);
    lv_obj_add_event_cb(s_info, info_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_style_text_color(s_info, lv_color_hex(0x606060), 0);

    /* Horizontal row holding "Connect" + "Pair" buttons below the subtitle. */
    s_btn_row = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_btn_row);
    lv_obj_set_size(s_btn_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_btn_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_btn_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_btn_row, 16, 0);
    lv_obj_add_flag(s_btn_row, LV_OBJ_FLAG_HIDDEN);

    s_connect_btn = lv_btn_create(s_btn_row);
    lv_obj_set_style_pad_hor(s_connect_btn, 32, 0);
    lv_obj_set_style_pad_ver(s_connect_btn, 14, 0);
    lv_obj_set_style_bg_color(s_connect_btn, lv_color_hex(0x1f6feb), 0);
    lv_obj_set_style_radius(s_connect_btn, 8, 0);
    lv_obj_add_event_cb(s_connect_btn, connect_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *btn_lbl = lv_label_create(s_connect_btn);
    lv_label_set_text(btn_lbl, "Connect");
    lv_obj_set_style_text_color(btn_lbl, lv_color_white(), 0);
    lv_obj_center(btn_lbl);

    s_pair_btn = lv_btn_create(s_btn_row);
    lv_obj_set_style_pad_hor(s_pair_btn, 24, 0);
    lv_obj_set_style_pad_ver(s_pair_btn, 14, 0);
    lv_obj_set_style_bg_color(s_pair_btn, lv_color_hex(0x28303d), 0);
    lv_obj_set_style_radius(s_pair_btn, 8, 0);
    lv_obj_add_event_cb(s_pair_btn, pair_btn_cb, LV_EVENT_CLICKED, NULL);
    s_pair_lbl = lv_label_create(s_pair_btn);
    lv_label_set_text(s_pair_lbl, "Pair");
    lv_obj_set_style_text_color(s_pair_lbl, lv_color_white(), 0);
    lv_obj_center(s_pair_lbl);

    if (aa_forget_phone_supported()) {
        s_forget_btn = lv_btn_create(s_btn_row);
        lv_obj_set_style_pad_hor(s_forget_btn, 20, 0);
        lv_obj_set_style_pad_ver(s_forget_btn, 14, 0);
        lv_obj_set_style_bg_color(s_forget_btn, lv_color_hex(0x743c30), 0);
        lv_obj_set_style_radius(s_forget_btn, 8, 0);
        lv_obj_add_event_cb(s_forget_btn, forget_btn_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *forget_lbl = lv_label_create(s_forget_btn);
        lv_label_set_text(forget_lbl, "Forget phone");
        lv_obj_set_style_text_color(forget_lbl, lv_color_white(), 0);
        lv_obj_center(forget_lbl);
    }

    pal_ui_unlock();
    s_initialized = true;
    return ESP_OK;
}

void idle_screen_show(const char *line1, const char *line2)
{
    snprintf(s_line1, sizeof(s_line1), "%s", line1 ? line1 : "");
    snprintf(s_line2, sizeof(s_line2), "%s", line2 ? line2 : "");
    s_title_color = 0xffffff;
    if (!s_initialized) {
        return;
    }
    if (pal_ui_lock(200)) {
        apply_cached();
        lv_obj_clear_flag(s_root, LV_OBJ_FLAG_HIDDEN);
        pal_ui_unlock();
    }
}

void idle_screen_set_state(idle_screen_state_t state, const char *detail)
{
    const char *title;
    uint32_t    color;
    switch (state) {
    case IDLE_STATE_CONNECTING: title = "Connecting...";  color = 0xffc043; break;
    case IDLE_STATE_CONNECTED:  title = "Connected";      color = 0x4cd964; break;
    default:                    title = "Disconnected";   color = 0xff6b6b; break;
    }
    snprintf(s_line1, sizeof(s_line1), "%s", title);
    snprintf(s_line2, sizeof(s_line2), "%s", detail ? detail : "");
    s_title_color = color;
    if (!s_initialized) {
        return;
    }
    if (pal_ui_lock(200)) {
        apply_cached();
        pal_ui_unlock();
    }
}

void idle_screen_set_info(const char *info)
{
    snprintf(s_info_txt, sizeof(s_info_txt), "%s", info ? info : "");
    if (!s_initialized) {
        return;
    }
    if (pal_ui_lock(200)) {
        lv_label_set_text(s_info, s_info_txt);
        pal_ui_unlock();
    }
}

void idle_screen_refresh(void)
{
    if (!s_initialized) {
        return;
    }
    if (pal_ui_lock(200)) {
        apply_cached();
        lv_obj_clear_flag(s_root, LV_OBJ_FLAG_HIDDEN);
        /* The video sink wrote the last AA frame straight to the panel
         * framebuffer; LVGL only redraws dirty regions, so without this
         * the user would see a frozen frame instead of the idle text. */
        lv_obj_invalidate(lv_scr_act());
        pal_ui_unlock();
    }
}

void idle_screen_hide(void)
{
    if (!s_initialized) {
        return;
    }
    if (pal_ui_lock(200)) {
        lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
        pal_ui_unlock();
    }
}

void idle_screen_set_connect_visible(bool visible)
{
    idle_screen_set_buttons(visible, visible);
}

void idle_screen_set_buttons(bool connect_visible, bool pair_visible)
{
    idle_screen_set_buttons_ex(connect_visible, pair_visible, pair_visible);
}

void idle_screen_set_buttons_ex(bool connect_visible, bool pair_visible, bool forget_visible)
{
    if (!s_initialized) {
        return;
    }
    if (pal_ui_lock(200)) {
        if (connect_visible) lv_obj_clear_flag(s_connect_btn, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_connect_btn, LV_OBJ_FLAG_HIDDEN);
        if (pair_visible) lv_obj_clear_flag(s_pair_btn, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_pair_btn, LV_OBJ_FLAG_HIDDEN);
        if (s_forget_btn) {
            if (forget_visible) lv_obj_clear_flag(s_forget_btn, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(s_forget_btn, LV_OBJ_FLAG_HIDDEN);
        }
        if (connect_visible || pair_visible || (s_forget_btn && forget_visible)) {
            lv_obj_clear_flag(s_btn_row, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_btn_row, LV_OBJ_FLAG_HIDDEN);
        }
        pal_ui_unlock();
    }
}

void idle_screen_set_pair_active(bool active)
{
    if (!s_initialized || !s_pair_btn || !s_pair_lbl) {
        return;
    }
    if (pal_ui_lock(200)) {
        lv_label_set_text(s_pair_lbl, active ? "Pairing..." : "Pair");
        lv_obj_set_style_bg_color(s_pair_btn,
            lv_color_hex(active ? 0xd97706 : 0x28303d), 0);
        pal_ui_unlock();
    }
}
