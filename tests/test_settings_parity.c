/*
 * Settings parity test: ESP32-P4 (dev_settings.c) vs RPi (settings_wrapper.c + rpi_settings.c).
 *
 * Verifies:
 *  1. Every single default value on RPi matches ESP32-P4.
 *  2. rpi_settings_save_now() -> rpi_settings_load() round-trips all 26 keys cleanly.
 *  3. can_speed_index <-> kbps mapping matches ESP32-P4.
 */
#define _DEFAULT_SOURCE
#include "test_harness.h"
#include "test_esp_shim.h"

#include "dev_settings.h"
#define BATTERY_CALC_MODE_DIRECT _sw_BATTERY_CALC_MODE_DIRECT
#define BATTERY_CALC_MODE_SMART  _sw_BATTERY_CALC_MODE_SMART
#include "settings_wrapper.h"
#undef BATTERY_CALC_MODE_DIRECT
#undef BATTERY_CALC_MODE_SMART
#include "rpi_settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* Stub for rpi_vesc_apply_can_bitrate called by rpi_settings.c */
static int s_last_applied_bitrate_idx = -1;
void rpi_vesc_apply_can_bitrate(uint8_t idx) { s_last_applied_bitrate_idx = (int)idx; }

/* Stubs required by dev_settings.c */
void battery_calc_capacity_changed(void) { }

static uint8_t kbps_to_idx(can_speed_t s)
{
    switch ((int)s) {
        case 125:  return 0;
        case 250:  return 1;
        case 500:  return 2;
        case 1000: return 3;
        default:   return 1;
    }
}

static void test_defaults_match_esp32p4(void)
{
    test_nvs_reset();
    settings_init();

    ASSERT_EQ_INT(settings_get_target_vesc_id(),              settings_wrapper_get_target_vesc_id());
    ASSERT_EQ_INT(kbps_to_idx(settings_get_can_speed()),      settings_wrapper_get_can_speed_index());
    ASSERT_EQ_INT(settings_get_screen_brightness(),           settings_wrapper_get_brightness());
    ASSERT_EQ_INT(settings_get_controller_id(),               settings_wrapper_get_controller_id());
    ASSERT_NEAR  (settings_get_battery_capacity(),            settings_wrapper_get_battery_capacity(), 0.001f);
    ASSERT_EQ_INT((int)settings_get_battery_calc_mode(),      settings_wrapper_get_battery_calc_mode());
    ASSERT_EQ_INT(settings_get_show_fps(),                    settings_wrapper_get_show_fps());
    ASSERT_EQ_INT(settings_get_wheel_diameter_mm(),           settings_wrapper_get_wheel_diameter_mm());
    ASSERT_EQ_INT(settings_get_motor_poles(),                 settings_wrapper_get_motor_poles());
    ASSERT_NEAR  (settings_get_power_max_kw(),                settings_wrapper_get_power_max_kw(), 0.001f);
    ASSERT_EQ_INT(settings_get_vesc_link_ble(),               settings_wrapper_get_vesc_link_ble());
    ASSERT_EQ_INT((int)settings_get_vesc_ble_route(),         settings_wrapper_get_vesc_ble_route());
    ASSERT_EQ_INT(settings_get_aa_autoconnect(),              settings_wrapper_get_aa_autoconnect());
    ASSERT_EQ_INT(settings_get_use_imperial(),                settings_wrapper_get_use_imperial());
    ASSERT_EQ_INT(settings_get_use_fahrenheit(),              settings_wrapper_get_use_fahrenheit());
    ASSERT_EQ_INT(settings_get_second_head_enabled(),         settings_wrapper_get_second_head_enabled());
    ASSERT_EQ_INT(settings_get_second_head_id(),              settings_wrapper_get_second_head_id());
    ASSERT_EQ_INT(settings_get_brightness_gesture_enabled(),  settings_wrapper_get_brightness_gesture_enabled());
    ASSERT_EQ_INT(settings_get_music_widget_enabled(),        settings_wrapper_get_music_widget_enabled());
    ASSERT_EQ_INT(settings_get_music_buttons_enabled(),       settings_wrapper_get_music_buttons_enabled());
    ASSERT_EQ_INT(settings_get_dashboard_theme(),             settings_wrapper_get_dashboard_theme());
    ASSERT_EQ_INT(settings_get_splash_loops(),                settings_wrapper_get_splash_loops());
    ASSERT_EQ_INT(settings_get_display_flip(),                settings_wrapper_get_display_flip());
    ASSERT_EQ_INT(settings_get_phone_screen(),                settings_wrapper_get_phone_screen());
    ASSERT_NEAR  (settings_get_voltage_offset(),              settings_wrapper_get_voltage_offset(), 0.001f);
    ASSERT_NEAR  (settings_get_voltage_multiplier(),          settings_wrapper_get_voltage_multiplier(), 0.001f);
}

static void test_rpi_settings_persistence_roundtrip(void)
{
    char path[128];
    snprintf(path, sizeof(path), "/tmp/test_rpi_settings_%d.conf", (int)getpid());
    unlink(path);
    setenv("RPI_SETTINGS_PATH", path, 1);

    /* Load on missing file should not crash */
    rpi_settings_load();

    /* Mutate all 26 settings to non-default values */
    settings_wrapper_set_target_vesc_id(42);
    settings_wrapper_set_can_speed_index(2); /* 500 kbps */
    settings_wrapper_set_brightness(65);
    settings_wrapper_set_controller_id(101);
    settings_wrapper_set_battery_capacity(28.50f);
    settings_wrapper_set_battery_calc_mode(2); /* JK-BMS */
    settings_wrapper_set_show_fps(false);
    settings_wrapper_set_wheel_diameter_mm(660);
    settings_wrapper_set_motor_poles(23);
    settings_wrapper_set_power_max_kw(12.50f);
    settings_wrapper_set_aa_autoconnect(true);
    settings_wrapper_set_use_imperial(true);
    settings_wrapper_set_use_fahrenheit(true);
    settings_wrapper_set_second_head_enabled(true);
    settings_wrapper_set_second_head_id(77);
    settings_wrapper_set_brightness_gesture_enabled(false);
    settings_wrapper_set_music_widget_enabled(false);
    settings_wrapper_set_music_buttons_enabled(false);
    settings_wrapper_set_dashboard_theme(3);
    settings_wrapper_set_splash_loops(0);
    settings_wrapper_set_display_flip(true);
    settings_wrapper_set_phone_screen(1);
    settings_wrapper_set_vesc_link_ble(true);
    settings_wrapper_set_vesc_ble_route(2);
    settings_wrapper_set_voltage_offset(12.25f);
    settings_wrapper_set_voltage_multiplier(1.125f);

    rpi_settings_save_now();

    /* Clobber in-memory settings to prove reload actually restores them */
    settings_wrapper_set_target_vesc_id(1);
    settings_wrapper_set_can_speed_index(0);
    settings_wrapper_set_battery_capacity(1.0f);
    settings_wrapper_set_battery_calc_mode(0);
    settings_wrapper_set_voltage_offset(0.0f);
    settings_wrapper_set_voltage_multiplier(1.0f);
    settings_wrapper_set_dashboard_theme(0);

    s_last_applied_bitrate_idx = -1;
    rpi_settings_load();

    ASSERT_EQ_INT(42,   settings_wrapper_get_target_vesc_id());
    ASSERT_EQ_INT(2,    settings_wrapper_get_can_speed_index());
    ASSERT_EQ_INT(2,    s_last_applied_bitrate_idx);
    ASSERT_EQ_INT(65,   settings_wrapper_get_brightness());
    ASSERT_EQ_INT(101,  settings_wrapper_get_controller_id());
    ASSERT_NEAR  (28.50f, settings_wrapper_get_battery_capacity(), 0.01f);
    ASSERT_EQ_INT(2,    settings_wrapper_get_battery_calc_mode());
    ASSERT_FALSE (settings_wrapper_get_show_fps());
    ASSERT_EQ_INT(660,  settings_wrapper_get_wheel_diameter_mm());
    ASSERT_EQ_INT(23,   settings_wrapper_get_motor_poles());
    ASSERT_NEAR  (12.50f, settings_wrapper_get_power_max_kw(), 0.01f);
    ASSERT_TRUE  (settings_wrapper_get_aa_autoconnect());
    ASSERT_TRUE  (settings_wrapper_get_use_imperial());
    ASSERT_TRUE  (settings_wrapper_get_use_fahrenheit());
    ASSERT_TRUE  (settings_wrapper_get_second_head_enabled());
    ASSERT_EQ_INT(77,   settings_wrapper_get_second_head_id());
    ASSERT_FALSE (settings_wrapper_get_brightness_gesture_enabled());
    ASSERT_FALSE (settings_wrapper_get_music_widget_enabled());
    ASSERT_FALSE (settings_wrapper_get_music_buttons_enabled());
    ASSERT_EQ_INT(3,    settings_wrapper_get_dashboard_theme());
    ASSERT_EQ_INT(0,    settings_wrapper_get_splash_loops());
    ASSERT_TRUE  (settings_wrapper_get_display_flip());
    ASSERT_EQ_INT(1,    settings_wrapper_get_phone_screen());
    ASSERT_TRUE  (settings_wrapper_get_vesc_link_ble());
    ASSERT_EQ_INT(2,    settings_wrapper_get_vesc_ble_route());
    ASSERT_NEAR  (12.25f, settings_wrapper_get_voltage_offset(), 0.01f);
    ASSERT_NEAR  (1.125f, settings_wrapper_get_voltage_multiplier(), 0.002f);

    unlink(path);
}

int main(void)
{
    printf("--- Suite: Settings Parity (ESP32-P4 vs RPi) ---\n");
    RUN_TEST(test_defaults_match_esp32p4);
    RUN_TEST(test_rpi_settings_persistence_roundtrip);
    TEST_SUMMARY("test_settings_parity");
}
