#include "aa_stub.h"
#include "ble_nav.h"
#include "dashboard_theme.h"
#include "idle_screen.h"
#include "nav_screen.h"
#include "rpi_aa_bt.h"
#include "rpi_aa_server.h"
#include "rpi_fbdev.h"
#include "rpi_wifi_sta.h"
#include "settings_wrapper.h"
#include "touch_input.h"
#include "lvgl/lvgl.h"

#include <stdio.h>
#include <string.h>

extern touch_mode_t rpi_touch_get_mode(void);

static lv_obj_t *s_aa_screen = NULL;
static bool      s_in_aa_mode = false;
static bool      s_in_nav_mode = false;
static int       s_last_state = -1;
static int       s_last_saved = -2;
static char      s_last_detail[160] = "";

static void sync_idle_screen_cb(lv_timer_t *t)
{
    (void)t;
    bool aa_live   = rpi_aa_server_is_connected();
    bool bt_conn   = rpi_aa_bt_is_connecting();
    bool bt_pair   = rpi_aa_bt_is_pairing();
    bool wifi_dbg  = !rpi_wifi_sta_aa_ready();
    int saved = rpi_aa_bt_saved_phone_state();
    bool has_phone = saved == 1;
    static char previous[80];
    char phone[80];
    rpi_aa_phone_caption(phone,sizeof phone);
    idle_screen_on_info(!aa_live ? rpi_aa_next_phone : NULL);

    idle_screen_state_t st = aa_live ? IDLE_STATE_CONNECTED
                           : (bt_conn || bt_pair) ? IDLE_STATE_CONNECTING
                                                                 : IDLE_STATE_DISCONNECTED;
    char pair_detail[160];
    snprintf(pair_detail, sizeof pair_detail, "Bluetooth visible - pair %s on your phone", rpi_aa_bt_ssid());
    const char *forget_feedback = rpi_aa_forget_feedback();
    const char *detail = aa_live  ? "Android Auto projection active"
                       : forget_feedback ? forget_feedback
                       : (wifi_dbg && (bt_conn || bt_pair)) ? "Switching Wi-Fi to Android Auto..."
                       : bt_pair  ? pair_detail
                       : saved < 0 ? "Checking saved phone..."
                       : wifi_dbg ? "Bluetooth pairing available • Android Auto disabled"
                       : (bt_conn || rpi_aa_manual_window()) ? rpi_aa_bt_status()
                                  : "Waiting for phone";

    idle_screen_set_pair_active(bt_pair && !aa_live);

    if (strcmp(phone,previous) || (int)st != s_last_state || saved != s_last_saved || strcmp(detail, s_last_detail) != 0) {
        snprintf(previous,sizeof previous,"%s",phone);
        s_last_saved = saved;
        s_last_state = (int)st;
        snprintf(s_last_detail, sizeof(s_last_detail), "%s", detail);
        idle_screen_set_state(st, detail);
        idle_screen_set_buttons_ex(!aa_live && has_phone, !aa_live && saved == 0, !aa_live && has_phone);

        char info[96];
        if (wifi_dbg) {
            snprintf(info, sizeof(info), "Wi-Fi Client (Debug) ON  •  Connect or Pair to switch to AA");
        } else {
            snprintf(info, sizeof(info), "%s  •  192.168.4.1:5288", rpi_aa_bt_ssid());
        }
        idle_screen_set_info(!aa_live && saved>0 && phone[0] ? phone : info);
    }

    /* If AA session dropped while user is viewing AA, show idle_screen immediately */
    if (s_in_aa_mode && !aa_live && rpi_fbdev_is_video_active()) {
        rpi_fbdev_set_video_active(false);
        touch_input_set_mode(TOUCH_MODE_LVGL);
        idle_screen_refresh();
    }
    /* If AA session just connected while user is viewing AA idle screen, switch straight to live video */
    if (s_in_aa_mode && aa_live && !rpi_fbdev_is_video_active()) {
        idle_screen_hide();
        rpi_fbdev_set_video_active(true);
        touch_input_set_mode(TOUCH_MODE_AA);
    }
}

void aa_stub_init(void)
{
    if (s_aa_screen) return;

    lv_obj_t *prev = lv_scr_act();
    s_aa_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_aa_screen, lv_color_hex(0x0a0a0a), 0);
    lv_obj_set_style_bg_opa(s_aa_screen, LV_OPA_COVER, 0);
    lv_scr_load(s_aa_screen);
    idle_screen_init();
    idle_screen_set_state(IDLE_STATE_DISCONNECTED, "Waiting for phone");
    idle_screen_set_info("AAHU  •  192.168.4.1:5288");
    idle_screen_set_buttons_ex(false, false, false);
    idle_screen_show("Disconnected", "Waiting for phone");

    if (prev && prev != s_aa_screen) {
        lv_scr_load(prev);
    }

    lv_timer_create(sync_idle_screen_cb, 250, NULL);
}

void aa_stub_show(bool show)
{
    if (!s_aa_screen) return;
    if (show) {
        /* Honour Settings -> Phone Screen (0 = Android Auto, 1 = Navigator), matching main/ui_mode.c */
        if (settings_wrapper_get_phone_screen() == 1 && nav_screen_get() != NULL) {
            s_in_aa_mode = false;
            s_in_nav_mode = true;
            rpi_fbdev_set_video_active(false);
            touch_input_set_mode(TOUCH_MODE_LVGL);
            nav_screen_set_active(true);
            lv_scr_load(nav_screen_get());
            lv_obj_invalidate(nav_screen_get());
            ble_nav_notify_state();
            fprintf(stderr, "ui_mode: switched to NAV\n");
            return;
        }
        s_in_nav_mode = false;
        nav_screen_set_active(false);
        ble_nav_notify_state();
        s_in_aa_mode = true;
        lv_scr_load(s_aa_screen);
        if (rpi_aa_server_is_connected()) {
            idle_screen_hide();
            rpi_fbdev_set_video_active(true);
            touch_input_set_mode(TOUCH_MODE_AA);
            fprintf(stderr, "ui_mode: switched to AA (live video)\n");
        } else {
            rpi_fbdev_set_video_active(false);
            touch_input_set_mode(TOUCH_MODE_LVGL);
            idle_screen_refresh();
            fprintf(stderr, "ui_mode: switched to AA (idle_screen)\n");
        }
    } else {
        s_in_aa_mode = false;
        if (s_in_nav_mode) {
            s_in_nav_mode = false;
            nav_screen_set_active(false);
            ble_nav_notify_state();
        }
        rpi_fbdev_set_video_active(false);
        touch_input_set_mode(TOUCH_MODE_LVGL);
        lv_obj_t *dash = dashboard_theme_active_screen();
        if (dash) {
            lv_scr_load(dash);
            lv_obj_invalidate(dash);
        }
        fprintf(stderr, "ui_mode: switched to VESC dashboard\n");
    }
}

bool aa_stub_is_visible(void)
{
    return s_in_aa_mode || s_in_nav_mode;
}

void aa_stub_toggle(void)
{
    bool currently_phone = s_in_aa_mode || s_in_nav_mode || rpi_fbdev_is_video_active();
    aa_stub_show(!currently_phone);
}
