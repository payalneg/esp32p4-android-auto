#include "ui_sink.h"

#include <math.h>
#include <string.h>

ui_sink_t g_ui;

static lv_obj_t    s_dash_scr = { .dummy = 1 };
static lv_obj_t   *s_act_scr  = &s_dash_scr;
static bool        s_demo     = false;
static bms_telem_t s_bms;

#define MAX_TIMERS 16
static lv_timer_t s_timers[MAX_TIMERS];

void test_lv_reset(void)
{
    memset(s_timers, 0, sizeof(s_timers));
    s_act_scr = &s_dash_scr;
}

void test_lv_set_active_screen(lv_obj_t *scr)
{
    s_act_scr = scr;
}

lv_obj_t *lv_scr_act(void)
{
    return s_act_scr;
}

lv_obj_t *dashboard_theme_active_screen(void)
{
    return &s_dash_scr;
}

lv_timer_t *lv_timer_create(lv_timer_cb_t cb, uint32_t period, void *user_data)
{
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (!s_timers[i].active) {
            s_timers[i].cb           = cb;
            s_timers[i].period       = period;
            s_timers[i].user_data    = user_data;
            s_timers[i].repeat_count = -1;
            s_timers[i].active       = true;
            return &s_timers[i];
        }
    }
    return NULL;
}

void lv_timer_del(lv_timer_t *t)
{
    if (t) t->active = false;
}

void lv_timer_set_repeat_count(lv_timer_t *t, int32_t repeat_count)
{
    if (t) t->repeat_count = repeat_count;
}

void test_lv_fire_all_timers(void)
{
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (s_timers[i].active && s_timers[i].cb) {
            s_timers[i].cb(&s_timers[i]);
            if (s_timers[i].repeat_count > 0) {
                s_timers[i].repeat_count--;
                if (s_timers[i].repeat_count == 0) {
                    s_timers[i].active = false;
                }
            }
        }
    }
}

void ui_sink_reset(void)
{
    memset(&g_ui, 0, sizeof(g_ui));
    g_ui.battery_proc    = -999.0f;
    g_ui.amp_hours       = -999.0f;
    g_ui.range           = -999.0f;
    g_ui.battery_voltage = -999.0f;
    g_ui.trip            = -999.0f;
    s_demo = false;
    memset(&s_bms, 0, sizeof(s_bms));
}

void ui_sink_set_demo(bool active)
{
    s_demo = active;
}

bool dashboard_demo_is_active(void)
{
    return s_demo;
}

void ui_sink_set_bms(const bms_telem_t *bms)
{
    if (bms) s_bms = *bms;
}

void ui_sink_clear_bms(void)
{
    memset(&s_bms, 0, sizeof(s_bms));
}

void bms_battery_get(bms_telem_t *out)
{
    if (out) *out = s_bms;
}

bool ui_sink_bms_provider(float *soc, float *remaining_ah, float *full_ah)
{
    if (!s_bms.connected || !s_bms.fresh || !isfinite(s_bms.soc) ||
        !isfinite(s_bms.full_ah) || s_bms.full_ah <= 0.0f) {
        return false;
    }
    if (soc)          *soc          = s_bms.soc;
    if (remaining_ah) *remaining_ah = s_bms.remaining_ah;
    if (full_ah)      *full_ah      = s_bms.full_ah;
    return true;
}

/* ---- Dashboard UI widget update sinks ---- */
void update_speed(float v)                   { g_ui.speed = v; g_ui.calls_speed++; }
void update_current(float v)                 { g_ui.current = v; }
void update_motor_current(float v)           { g_ui.motor_current = v; }
void update_battery_proc(float v)            { g_ui.battery_proc = v; g_ui.calls_battery_proc++; }
void update_amp_hours(float v)               { g_ui.amp_hours = v; g_ui.calls_amp_hours++; }
void update_battery_voltage(float v)         { g_ui.battery_voltage = v; g_ui.calls_battery_voltage++; }
void update_temp_fet(float v)                { g_ui.temp_fet = v; }
void update_temp_motor(float v)              { g_ui.temp_motor = v; }
void update_battery_temp(float v)            { g_ui.battery_temp = v; g_ui.calls_battery_temp++; }
void update_trip(float v)                    { g_ui.trip = v; g_ui.calls_trip++; }
void update_range(float v)                   { g_ui.range = v; g_ui.calls_range++; }
void update_odometer(float v)                { g_ui.odometer = v; }
void update_uptime(uint32_t v)               { g_ui.uptime = v; }
void update_fps(int v)                       { g_ui.fps = v; }
void update_esc_connection_status(bool c)    { g_ui.esc_connected = c; g_ui.calls_esc_status++; }
void update_cruise_control_status(bool c)    { g_ui.cruise_active = c; }
void hide_mode_text(void)                    { g_ui.mode_hidden = true; }

/* ---- Misc stubs used by rpi_vesc.c / rpi_settings.c ---- */
void rpi_ble_gatt_notify_nus_tx(const uint8_t *data, size_t len)
{
    g_ui.calls_nus_tx++;
    if (data && len <= sizeof(g_ui.last_nus_tx)) {
        memcpy(g_ui.last_nus_tx, data, len);
        g_ui.last_nus_tx_len = len;
    }
}

void rpi_fbdev_set_flip(bool flip) { (void)flip; }

/* Weak fallbacks for odo_persist / trip_persist when not linked */
__attribute__((weak)) float odo_persist_get_km(void) { return 0.0f; }
__attribute__((weak)) void  trip_persist_reset(void) { }
