#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Numeric values match the kbps payload — settings_wrapper.c maps them
 * to/from a 0..3 dropdown index. */
typedef enum {
    CAN_SPEED_125_KBPS  = 125,
    CAN_SPEED_250_KBPS  = 250,
    CAN_SPEED_500_KBPS  = 500,
    CAN_SPEED_1000_KBPS = 1000,
} can_speed_t;

typedef enum {
    VESC_LINK_KIND_CAN = 0,   /* TWAI bus */
    VESC_LINK_KIND_BLE = 1,   /* GATT central -> VESC Express NUS */
    VESC_LINK_KIND_USB = 2,   /* USB host CDC-ACM -> VESC USB VCP */
} vesc_link_kind_t;

typedef enum {
    BATTERY_CALC_MODE_DIRECT = 0,
    BATTERY_CALC_MODE_SMART  = 1,
    /* SOC and remaining/full Ah read directly from a JK-BMS over BLE.
     * Current still comes from the VESC; this mode only replaces the pack
     * gauge and the range estimate. Falls back to DIRECT while the BMS has
     * no fresh reading (not paired / out of range). */
    BATTERY_CALC_MODE_BMS    = 2,
} battery_calc_mode_t;

/* How a request is addressed on a BLE link.
 *
 * The device on the other end of the NUS link can be either the controller
 * itself (a BLE module hanging off the VESC's UART, or a VESC with built-in
 * BLE) or a separate adapter sitting on the CAN bus (a VESC Express). In the
 * first case the payload goes out as-is; in the second it has to be wrapped in
 * COMM_FORWARD_CAN so the adapter relays it to the right node — and the wrong
 * choice is silent: the request is accepted and simply never answered.
 *
 * AUTO asks the link who it is talking to (see vesc_ble_link.c) and then
 * decides per request: unwrapped for the node we are physically attached to,
 * wrapped for any other id (the second head, for instance). */
typedef enum {
    VESC_BLE_ROUTE_AUTO   = 0,
    VESC_BLE_ROUTE_DIRECT = 1,   /* never wrap */
    VESC_BLE_ROUTE_CAN    = 2,   /* always wrap in COMM_FORWARD_CAN */
} vesc_ble_route_t;

/* Loads cache from NVS. Idempotent — settings_ui_init() also calls this
 * via settings_wrapper_init(), so order between main and UI doesn't matter. */
void settings_init(void);

uint8_t              settings_get_target_vesc_id(void);
can_speed_t          settings_get_can_speed(void);
uint8_t              settings_get_screen_brightness(void);
uint8_t              settings_get_controller_id(void);
float                settings_get_battery_capacity(void);
battery_calc_mode_t  settings_get_battery_calc_mode(void);
bool                 settings_get_show_fps(void);
uint16_t             settings_get_wheel_diameter_mm(void);
uint8_t              settings_get_motor_poles(void);
float                settings_get_power_max_kw(void);
bool                 settings_get_vesc_emulator(void);
/* Which transport carries the VESC protocol. Takes effect immediately via the
 * hot-apply callback below. */
vesc_link_kind_t     settings_get_vesc_link_kind(void);
void                 settings_set_vesc_link_kind(vesc_link_kind_t kind);
/* Back-compat wrappers for callers that only knew CAN vs BLE. */
bool                 settings_get_vesc_link_ble(void);
void                 settings_set_vesc_link_ble(bool on);
/* BLE mode only: how requests are addressed — see vesc_ble_route_t. */
vesc_ble_route_t     settings_get_vesc_ble_route(void);
bool                 settings_get_aa_autoconnect(void);
bool                 settings_get_use_imperial(void);
bool                 settings_get_use_fahrenheit(void);
bool                 settings_get_second_head_enabled(void);
uint8_t              settings_get_second_head_id(void);
/* Brightness drag gesture on the dashboard: the invisible full-screen slider
 * that changes backlight when swiped. Default true. Disabling hides (and
 * therefore deactivates — LVGL skips hidden objects in hit-testing) the
 * slider on every theme that has one. */
bool                 settings_get_brightness_gesture_enabled(void);
/* Music widget on the dashboards: album art, track/artist and transport
 * buttons. Default true. Turning it off detaches the widget and leaves the
 * tile empty (the theme still owns the space). */
bool                 settings_get_music_widget_enabled(void);
bool                 settings_get_music_buttons_enabled(void);
/* Index into the dashboard-theme registry (see dashboard_theme.h). Default 0
 * = cockpit. Callers must clamp against dashboard_theme_count() since the
 * stored index could outrun the registry after a firmware downgrade. */
uint8_t              settings_get_dashboard_theme(void);

/* Hidden battery voltage. Volts subtracted from the scaled pack voltage
 * ("65 V pack shown as 45 V" = offset 20.0, multiplier 1.00). 0 leaves the
 * offset neutral. Tapping the voltage readout reveals the true value for
 * 10 s (see dashboard_voltage_reveal in custom/dashboard_theme.h); the value
 * itself is never persisted anywhere else, so nothing else on the device
 * starts lying. Range 0..100 V. */
float                settings_get_voltage_offset(void);

/* Display voltage multiplier. The dashboard shows
 * real_voltage * multiplier - offset (clamped at 0). 1.0 leaves the voltage
 * unscaled; the UI steps it by 0.01. Range 0.10..10.00. Tapping the voltage
 * readout reveals the real value for 10 s when either is active. */
float                settings_get_voltage_multiplier(void);

/* Boot-splash repeats: how many times the animated splash loops before the UI
 * is revealed. 0 = splash disabled entirely. Default 1. */
uint8_t              settings_get_splash_loops(void);

/* Flip the display output 180° for upside-down mounting. Render-level:
 * display_init picks the LVGL adapter rotation (90° vs 270°) from this at
 * boot, and the AA-video / splash / overlay / touch paths follow via
 * display_flip_active(). Takes effect on the NEXT reboot — the adapter's
 * rotation cannot change at runtime. */
bool                 settings_get_display_flip(void);

/* Which full-screen source the 3-finger gesture brings up from the dashboard:
 * 0 = Android Auto (the phone projecting over Wi-Fi), 1 = Navigator (the map
 * picture the companion app streams over BLE, see main/nav_screen.c). Default
 * 0. Only one of them can own the panel, so this is a plain choice, not a
 * pair of switches. */
uint8_t              settings_get_phone_screen(void);

/* Wall-clock API. RTC-only — relies on the vbat_experiment poke in
 * main.c to keep LP domain alive on USB-unplug via the CR2032 on H8.
 * If that experiment doesn't pan out on this silicon, time(NULL)
 * resets to 0 on every cold boot. */
uint32_t             settings_get_clock_secs_of_day(void);
void                 settings_set_clock_secs_of_day(uint32_t secs_of_day);

void settings_set_target_vesc_id(uint8_t id);
void settings_set_can_speed(can_speed_t speed);
void settings_set_screen_brightness(uint8_t brightness);
void settings_set_controller_id(uint8_t id);
void settings_set_battery_capacity(float capacity);
void settings_set_battery_calc_mode(battery_calc_mode_t mode);
void settings_set_show_fps(bool show);
void settings_set_wheel_diameter_mm(uint16_t diameter_mm);
void settings_set_motor_poles(uint8_t poles);
void settings_set_power_max_kw(float power_max_kw);
void settings_set_vesc_emulator(bool on);
void settings_set_vesc_link_kind(vesc_link_kind_t kind);
void settings_set_vesc_link_ble(bool on);
void settings_set_vesc_ble_route(vesc_ble_route_t route);
void settings_set_aa_autoconnect(bool on);
void settings_set_use_imperial(bool on);
void settings_set_use_fahrenheit(bool on);
void settings_set_second_head_enabled(bool on);
void settings_set_second_head_id(uint8_t id);
void settings_set_brightness_gesture_enabled(bool on);
void settings_set_music_widget_enabled(bool on);
void settings_set_music_buttons_enabled(bool on);
void settings_set_dashboard_theme(uint8_t theme);
void settings_set_splash_loops(uint8_t loops);
void settings_set_display_flip(bool on);
void settings_set_phone_screen(uint8_t which);
void settings_set_voltage_offset(float volts);
void settings_set_voltage_multiplier(float multiplier);

/* Debounced setters — update the RAM cache and fire any hot-apply callback
 * immediately, but DO NOT touch NVS. The UI pairs them with the matching
 * settings_persist_* call on a debounce timer, so rapid spinbox/slider
 * activity doesn't issue an nvs_commit on every tick. Without this, the
 * LVGL task spends ~100 ms per value-change in a flash write and starves
 * touch_input of the LVGL lock ("Failed to acquire LVGL lock"). */
void settings_set_target_vesc_id_volatile(uint8_t id);
void settings_set_screen_brightness_volatile(uint8_t brightness);
void settings_set_controller_id_volatile(uint8_t id);
void settings_set_battery_capacity_volatile(float capacity);
void settings_set_power_max_kw_volatile(float power_max_kw);
void settings_set_second_head_id_volatile(uint8_t id);
void settings_set_brightness_gesture_enabled_volatile(bool on);
void settings_set_music_widget_enabled_volatile(bool on);
void settings_set_music_buttons_enabled_volatile(bool on);
void settings_set_dashboard_theme_volatile(uint8_t theme);
void settings_set_wheel_diameter_mm_volatile(uint16_t diameter_mm);
void settings_set_voltage_offset_volatile(float volts);
void settings_set_voltage_multiplier_volatile(float multiplier);

void settings_persist_target_vesc_id(void);
void settings_persist_screen_brightness(void);
void settings_persist_controller_id(void);
void settings_persist_battery_capacity(void);
void settings_persist_power_max_kw(void);
void settings_persist_second_head_id(void);
void settings_persist_brightness_gesture_enabled(void);
void settings_persist_music_widget_enabled(void);
void settings_persist_music_buttons_enabled(void);
void settings_persist_dashboard_theme(void);
void settings_persist_wheel_diameter_mm(void);
void settings_persist_voltage_offset(void);
void settings_persist_voltage_multiplier(void);

/* Hot-apply hooks: registered by main once the corresponding subsystem is
 * up. settings_set_* fires the callback synchronously on the caller after
 * persisting (UI thread for set-from-UI). NULL allowed.
 *
 * Wired today: CAN speed, screen brightness, target VESC ID, controller ID.
 * Other setters just persist to NVS and are picked up on next boot. */
typedef void (*settings_can_speed_cb_t)(int new_kbps);
typedef void (*settings_brightness_cb_t)(uint8_t new_pct);
typedef void (*settings_target_id_cb_t)(uint8_t new_id);
typedef void (*settings_controller_id_cb_t)(uint8_t new_id);
typedef void (*settings_vesc_link_cb_t)(vesc_link_kind_t kind);
typedef void (*settings_aa_autoconnect_cb_t)(bool on);
typedef void (*settings_music_buttons_cb_t)(bool on);

void settings_register_can_speed_cb(settings_can_speed_cb_t cb);
void settings_register_brightness_cb(settings_brightness_cb_t cb);
void settings_register_target_id_cb(settings_target_id_cb_t cb);
void settings_register_controller_id_cb(settings_controller_id_cb_t cb);
void settings_register_vesc_link_cb(settings_vesc_link_cb_t cb);
void settings_register_aa_autoconnect_cb(settings_aa_autoconnect_cb_t cb);
void settings_register_music_buttons_cb(settings_music_buttons_cb_t cb);

/* Firmware-version strings shown on the Settings screen.
 *
 *   P4 — this binary's app descriptor version (esp_app_get_description()).
 *   BT — the D1 Mini BT-agent reporting on UART (bt_agent_get_version()).
 *   C6 — the ESP-Hosted co-processor (esp_hosted_get_coprocessor_fwversion).
 *
 * Setters take a short string (clipped to FW_INFO_MAX-1 chars + NUL); they
 * are safe to call from any task. Getter returns "" until the corresponding
 * setter has run, so UI code can render unconditionally and just see an
 * empty value while a subsystem is still bringing itself up. */
#define FW_INFO_MAX 24
void        fw_info_set_p4(const char *version);
void        fw_info_set_bt(const char *version);
void        fw_info_set_c6(const char *version);
const char *fw_info_get_p4(void);
const char *fw_info_get_bt(void);
const char *fw_info_get_c6(void);

/* The other OTA slot — the firmware this one replaced.
 *
 * An update always writes the slot that is not running, so the previous image
 * is still in flash and still bootable; these two let the user go back to it
 * from the device itself, which is the only route left when the new firmware
 * is what broke the screen. See components/dev_settings/fw_slots.c.
 *
 * fw_slots_other_label() fills `buf` with that image's version and returns
 * false when the slot is empty (a device that has never been updated).
 * fw_slots_boot_other() only points otadata at it — the caller reboots. */
bool        fw_slots_other_label(char *buf, size_t n);
esp_err_t   fw_slots_boot_other(void);

#ifdef __cplusplus
}
#endif
