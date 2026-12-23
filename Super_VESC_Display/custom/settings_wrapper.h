/*
	Copyright 2025 Super VESC Display
	
	Settings wrapper for LVGL GUI (works in simulator and on device)
*/

#ifndef SETTINGS_WRAPPER_H_
#define SETTINGS_WRAPPER_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stdbool.h>

#ifdef LV_REALDEVICE
/* On-device build pulls battery_calc_mode_t from the authoritative store;
 * otherwise the simulator-only enum below stands in. */
#include "dev_settings.h"
#endif

// CAN Speed options
typedef enum {
    CAN_SPEED_125 = 0,
    CAN_SPEED_250 = 1,
    CAN_SPEED_500 = 2,
    CAN_SPEED_1000 = 3
} can_speed_option_t;

#ifndef LV_REALDEVICE
// Simulator-only fallback. Device build uses the dev_settings enum.
typedef enum {
    BATTERY_CALC_MODE_DIRECT = 0,    // Direct from controller
    BATTERY_CALC_MODE_SMART  = 1     // Smart calculation
} battery_calc_mode_option_t;
#endif

// Wrapper functions for simulator compatibility
void settings_wrapper_init(void);
uint8_t settings_wrapper_get_target_vesc_id(void);
uint8_t settings_wrapper_get_can_speed_index(void);
uint8_t settings_wrapper_get_brightness(void);
uint8_t settings_wrapper_get_controller_id(void);
float settings_wrapper_get_battery_capacity(void);
uint8_t settings_wrapper_get_battery_calc_mode(void);
bool settings_wrapper_get_show_fps(void);
uint16_t settings_wrapper_get_wheel_diameter_mm(void);
uint8_t settings_wrapper_get_motor_poles(void);

void settings_wrapper_set_target_vesc_id(uint8_t id);
void settings_wrapper_set_can_speed_index(uint8_t index);
void settings_wrapper_set_brightness(uint8_t brightness);
void settings_wrapper_set_controller_id(uint8_t id);
void settings_wrapper_set_battery_capacity(float capacity);
void settings_wrapper_set_battery_calc_mode(uint8_t mode);
void settings_wrapper_set_show_fps(bool show);
void settings_wrapper_set_wheel_diameter_mm(uint16_t diameter_mm);
void settings_wrapper_set_motor_poles(uint8_t poles);

float settings_wrapper_get_power_max_kw(void);
void  settings_wrapper_set_power_max_kw(float power_max_kw);

bool  settings_wrapper_get_vesc_emulator(void);
void  settings_wrapper_set_vesc_emulator(bool on);

/* Which transport carries the VESC protocol: 0 = CAN bus, 1 = BLE to a VESC
 * Express adapter, 2 = USB host CDC-ACM (VESC USB VCP). Applied immediately
 * on the device. */
uint8_t settings_wrapper_get_vesc_link_kind(void);
void    settings_wrapper_set_vesc_link_kind(uint8_t kind);
/* Back-compat CAN/BLE wrappers. */
bool  settings_wrapper_get_vesc_link_ble(void);
void  settings_wrapper_set_vesc_link_ble(bool on);
/* BLE mode: how a request is addressed. 0 = auto (ask the link who it is
 * attached to and route per target), 1 = always direct, 2 = always through
 * COMM_FORWARD_CAN. Matches vesc_ble_route_t on the device. */
uint8_t settings_wrapper_get_vesc_ble_route(void);
void    settings_wrapper_set_vesc_ble_route(uint8_t route);

bool  settings_wrapper_get_aa_autoconnect(void);
void  settings_wrapper_set_aa_autoconnect(bool on);

/* Units: false = metric (km, km/h), true = imperial (mi, mph). */
bool  settings_wrapper_get_use_imperial(void);
void  settings_wrapper_set_use_imperial(bool on);

/* Convert canonical km / km/h to the user-selected display unit, and the
 * matching short labels ("KM"/"MI", "KM/H"/"MPH"). */
float        settings_wrapper_dist_to_display(float km);
float        settings_wrapper_speed_to_display(float kmh);
const char  *settings_wrapper_dist_unit(void);
const char  *settings_wrapper_speed_unit(void);

/* Temperature: false = Celsius, true = Fahrenheit. */
bool         settings_wrapper_get_use_fahrenheit(void);
void         settings_wrapper_set_use_fahrenheit(bool on);
float        settings_wrapper_temp_to_display(float celsius);
const char  *settings_wrapper_temp_unit(void);

/* Dual-head (two VESC controllers on one CAN bus). */
bool    settings_wrapper_get_second_head_enabled(void);
void    settings_wrapper_set_second_head_enabled(bool on);
uint8_t settings_wrapper_get_second_head_id(void);
void    settings_wrapper_set_second_head_id(uint8_t id);

/* Second head's temperatures, for themes that show both circuits. True (and
 * *fet / *motor filled) only when the second head is enabled AND its passive
 * CAN STATUS is fresh — see components/dev_settings/vesc_head2.h. Always false
 * in the simulator, so themes fall back to single-head rendering there. */
bool    settings_wrapper_head2_temps(float *fet, float *motor);

/* Brightness drag gesture on the dashboard (the invisible full-screen slider).
 * true = enabled. Applied per theme through dashboard_theme_ops_t.
 * brightness_gesture — see dashboard_brightness_gesture_refresh(). */
bool    settings_wrapper_get_brightness_gesture_enabled(void);
void    settings_wrapper_set_brightness_gesture_enabled(bool on);

/* Music widget (album art / track / transport) on the dashboards. Mirrors the
 * brightness gesture: true by default, persisted in NVS. */
bool    settings_wrapper_get_music_widget_enabled(void);
void    settings_wrapper_set_music_widget_enabled(bool on);

/* Transport buttons (prev/play/next) inside the music widget. On by default;
 * the card and its title/art stay when these are hidden. */
bool    settings_wrapper_get_music_buttons_enabled(void);
void    settings_wrapper_set_music_buttons_enabled(bool on);

/* Dashboard theme — index into the dashboard-theme registry (dashboard_theme.h). */
uint8_t settings_wrapper_get_dashboard_theme(void);
void    settings_wrapper_set_dashboard_theme(uint8_t theme);

/* Hidden battery voltage: volts subtracted from the value drawn on the
 * dashboard, 0 = off. See dashboard_voltage_reveal() (dashboard_theme.h). */
float settings_wrapper_get_voltage_offset(void);
void  settings_wrapper_set_voltage_offset(float volts);

/* Multiplier applied to the dashboard's shown pack voltage; 1.0 = unscaled. */
float settings_wrapper_get_voltage_multiplier(void);
void  settings_wrapper_set_voltage_multiplier(float multiplier);

/* Boot-splash repeats: 0 = off, N = play the animated splash N times at boot. */
uint8_t settings_wrapper_get_splash_loops(void);
void    settings_wrapper_set_splash_loops(uint8_t loops);

/* Flip the display 180° for upside-down mounting. Hot-applies on device
 * (panel scan direction + touch inversion); no-op in the simulator. */
bool settings_wrapper_get_display_flip(void);
void settings_wrapper_set_display_flip(bool on);

/* What the 3-finger gesture brings up from the dashboard: 0 = Android Auto,
 * 1 = Navigator (the map the phone app streams over BLE). Only one of them
 * can own the panel. */
uint8_t settings_wrapper_get_phone_screen(void);
void    settings_wrapper_set_phone_screen(uint8_t which);

uint32_t settings_wrapper_get_clock_secs_of_day(void);
void     settings_wrapper_set_clock_secs_of_day(uint32_t secs_of_day);

/* Debounced (volatile + persist) variants: update the cache and hot-apply
 * immediately, defer the NVS commit to a UI-level debounce timer so rapid
 * spinbox/slider clicks don't stall the LVGL task in a flash write. */
void settings_wrapper_set_target_vesc_id_volatile(uint8_t id);
void settings_wrapper_set_brightness_volatile(uint8_t brightness);
void settings_wrapper_set_controller_id_volatile(uint8_t id);
void settings_wrapper_set_battery_capacity_volatile(float capacity);
void settings_wrapper_set_power_max_kw_volatile(float power_max_kw);
void settings_wrapper_set_second_head_id_volatile(uint8_t id);
void settings_wrapper_set_brightness_gesture_enabled_volatile(bool on);
void settings_wrapper_set_music_widget_enabled_volatile(bool on);
void settings_wrapper_set_music_buttons_enabled_volatile(bool on);
void settings_wrapper_set_dashboard_theme_volatile(uint8_t theme);
void settings_wrapper_set_wheel_diameter_mm_volatile(uint16_t diameter_mm);
void settings_wrapper_set_voltage_offset_volatile(float volts);
void settings_wrapper_set_voltage_multiplier_volatile(float multiplier);

void settings_wrapper_persist_target_vesc_id(void);
void settings_wrapper_persist_brightness(void);
void settings_wrapper_persist_controller_id(void);
void settings_wrapper_persist_battery_capacity(void);
void settings_wrapper_persist_power_max_kw(void);
void settings_wrapper_persist_second_head_id(void);
void settings_wrapper_persist_brightness_gesture_enabled(void);
void settings_wrapper_persist_music_widget_enabled(void);
void settings_wrapper_persist_music_buttons_enabled(void);
void settings_wrapper_persist_dashboard_theme(void);
void settings_wrapper_persist_wheel_diameter_mm(void);
void settings_wrapper_persist_voltage_offset(void);
void settings_wrapper_persist_voltage_multiplier(void);

/* Apply pending mode change by rebooting the device. On the device this
 * calls esp_restart() and does not return; in the simulator it just logs
 * a message and returns so the test harness can carry on. */
void settings_wrapper_apply_restart(void);

// Utility function
int settings_wrapper_can_speed_to_kbps(uint8_t index);

// Speed calculation functions
float settings_wrapper_calculate_speed_kmh(float erpm);

#ifdef __cplusplus
}
#endif

#endif /* SETTINGS_WRAPPER_H_ */

