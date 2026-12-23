#include "dev_settings.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "vesc_battery_calc.h"

static const char *TAG = "dev_settings";
#define NS "vesc_cfg"

/* RAM cache — populated once on settings_init(). Setters update both NVS
 * and cache, getters return cache. The cache is the source of truth at
 * runtime; NVS is only re-read on cold boot. */
static struct {
    bool                 loaded;
    uint8_t              target_vesc_id;
    can_speed_t          can_speed;
    uint8_t              brightness;
    uint8_t              controller_id;
    float                battery_capacity;
    battery_calc_mode_t  battery_calc_mode;
    bool                 show_fps;
    uint16_t             wheel_diameter_mm;
    uint8_t              motor_poles;
    float                power_max_kw;
    bool                 vesc_emulator;
    /* Which transport talks to the motor controller: CAN bus, BLE to a VESC
     * Express adapter, or USB host CDC-ACM to the VESC's own VCP port. */
    vesc_link_kind_t     vesc_link_kind;
    /* In BLE mode: how requests are addressed — see vesc_ble_route_t. */
    vesc_ble_route_t     vesc_ble_route;
    bool                 aa_autoconnect;
    bool                 use_imperial;
    bool                 use_fahrenheit;
    bool                 second_head_enabled;
    bool                 brightness_gesture_enabled;
    bool                 music_widget_enabled;
    bool                 music_buttons_enabled;
    uint8_t              second_head_id;
    uint8_t              dashboard_theme;
    uint8_t              splash_loops;     /* boot-splash repeats; 0 = off */
    bool                 display_flip;     /* 180° flip for upside-down mount */
    uint8_t              phone_screen;     /* 0 = Android Auto, 1 = Navigator */
    /* Volts subtracted from the displayed pack voltage; 0 = show the truth. */
    float                voltage_offset;
    /* Multiplier applied to the displayed pack voltage; 1.0 = unscaled. */
    float                voltage_multiplier;
} s_cache;

/* The BLE backend lives in main/ and re-runs its adapter probe when the route
 * setting changes. Weak so the simulator and anything that links dev_settings
 * without the backend still resolve. */
__attribute__((weak)) void vesc_ble_link_route_changed(void) {}

static settings_can_speed_cb_t     s_can_speed_cb;
static settings_brightness_cb_t    s_brightness_cb;
static settings_target_id_cb_t     s_target_id_cb;
static settings_controller_id_cb_t s_controller_id_cb;
static settings_aa_autoconnect_cb_t s_aa_autoconnect_cb;
static settings_vesc_link_cb_t     s_vesc_link_cb;
static settings_music_buttons_cb_t s_music_buttons_cb;

/* Validate a kbps value (read from NVS / passed by callers). Bad values
 * fall back to the Kconfig default. The UI dropdown can only produce one
 * of these four, but NVS contents could be anything if the partition was
 * tampered with or migrated from an older firmware. */
static can_speed_t sanitize_can_speed(uint16_t v) {
    switch (v) {
        case 125:  return CAN_SPEED_125_KBPS;
        case 250:  return CAN_SPEED_250_KBPS;
        case 500:  return CAN_SPEED_500_KBPS;
        case 1000: return CAN_SPEED_1000_KBPS;
        default:   return (can_speed_t)CONFIG_VESC_CAN_SPEED_KBPS;
    }
}

/* 0 turns the masked-voltage feature off; 100 V is already more than any pack
 * this dashboard is meant to drive, and a bogus NVS value must not make the
 * readout negative or silent. */
static float sanitize_voltage_offset(float v) {
    if (!isfinite(v) || v < 0.0f) return 0.0f;
    if (v > 100.0f) return 100.0f;
    return v;
}

/* 1.0 is the off/default value; the UI steps in 0.01 and allows 0.10..10.00.
 * Reject non-finite values before they can poison the displayed voltage. */
#define VOLTAGE_MULTIPLIER_MIN 0.10f
#define VOLTAGE_MULTIPLIER_MAX 10.0f

static float sanitize_voltage_multiplier(float m) {
    if (!isfinite(m)) return 1.0f;
    if (m < VOLTAGE_MULTIPLIER_MIN) return VOLTAGE_MULTIPLIER_MIN;
    if (m > VOLTAGE_MULTIPLIER_MAX) return VOLTAGE_MULTIPLIER_MAX;
    return m;
}

static void load_from_nvs(void) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        /* Namespace missing on first boot — leave cache at defaults. */
        ESP_LOGI(TAG, "no NVS namespace yet, using defaults");
        return;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open RO failed: %s — using defaults",
                 esp_err_to_name(err));
        return;
    }

    uint8_t  u8;
    uint16_t u16;

    if (nvs_get_u8 (h, "tgt_vesc_id", &u8 ) == ESP_OK) s_cache.target_vesc_id    = u8;
    if (nvs_get_u16(h, "can_kbps",    &u16) == ESP_OK) s_cache.can_speed         = sanitize_can_speed(u16);
    if (nvs_get_u8 (h, "brightness",  &u8 ) == ESP_OK) s_cache.brightness        = u8;
    if (nvs_get_u8 (h, "ctrl_id",     &u8 ) == ESP_OK) s_cache.controller_id     = u8;
    if (nvs_get_u8 (h, "batt_calc",   &u8 ) == ESP_OK && u8 <= BATTERY_CALC_MODE_BMS)
        s_cache.battery_calc_mode = (battery_calc_mode_t)u8;
    if (nvs_get_u8 (h, "show_fps",    &u8 ) == ESP_OK) s_cache.show_fps          = (u8 != 0);
    if (nvs_get_u8 (h, "vesc_sim",    &u8 ) == ESP_OK) s_cache.vesc_emulator     = (u8 != 0);
    if (nvs_get_u8 (h, "link_kind",   &u8 ) == ESP_OK && u8 <= VESC_LINK_KIND_USB) {
        s_cache.vesc_link_kind = (vesc_link_kind_t)u8;
    } else if (nvs_get_u8 (h, "link_ble", &u8) == ESP_OK) {
        /* Pre-USB firmware stored only the CAN/BLE bit. */
        s_cache.vesc_link_kind = u8 ? VESC_LINK_KIND_BLE : VESC_LINK_KIND_CAN;
    }
    /* The pre-AUTO key "ble_fwd" is deliberately not read. It was a guess the
     * user had to make about hardware they could not inspect, and the wrong
     * half of it is the failure this whole mechanism exists to remove — so a
     * device carrying it starts over at AUTO rather than inheriting it. The
     * manual modes are still there for anything AUTO reads wrong. */
    if (nvs_get_u8 (h, "ble_route",   &u8 ) == ESP_OK && u8 <= VESC_BLE_ROUTE_CAN)
        s_cache.vesc_ble_route = (vesc_ble_route_t)u8;
    if (nvs_get_u8 (h, "aa_autocon",  &u8 ) == ESP_OK) s_cache.aa_autoconnect    = (u8 != 0);
    if (nvs_get_u8 (h, "use_imp",     &u8 ) == ESP_OK) s_cache.use_imperial      = (u8 != 0);
    if (nvs_get_u8 (h, "use_fahr",    &u8 ) == ESP_OK) s_cache.use_fahrenheit    = (u8 != 0);
    if (nvs_get_u8 (h, "sh_en",       &u8 ) == ESP_OK) s_cache.second_head_enabled = (u8 != 0);
    if (nvs_get_u8 (h, "br_gest_en",  &u8 ) == ESP_OK) s_cache.brightness_gesture_enabled = (u8 != 0);
    if (nvs_get_u8 (h, "music_wdg",   &u8 ) == ESP_OK) s_cache.music_widget_enabled = (u8 != 0);
    if (nvs_get_u8 (h, "music_btn",   &u8 ) == ESP_OK) s_cache.music_buttons_enabled = (u8 != 0);
    if (nvs_get_u8 (h, "sh_id",       &u8 ) == ESP_OK) s_cache.second_head_id    = u8;
    if (nvs_get_u8 (h, "dash_theme",  &u8 ) == ESP_OK) s_cache.dashboard_theme   = u8;
    if (nvs_get_u8 (h, "splash_loops",&u8 ) == ESP_OK) s_cache.splash_loops      = u8;
    if (nvs_get_u8 (h, "disp_flip",   &u8 ) == ESP_OK) s_cache.display_flip      = (u8 != 0);
    if (nvs_get_u8 (h, "phone_scr",   &u8 ) == ESP_OK) s_cache.phone_screen     = (u8 > 1) ? 0 : u8;
    if (nvs_get_u16(h, "wheel_mm",    &u16) == ESP_OK) s_cache.wheel_diameter_mm = u16;
    if (nvs_get_u8 (h, "motor_poles", &u8 ) == ESP_OK) s_cache.motor_poles       = u8;

    /* float via blob — NVS has no native float type. */
    size_t sz = sizeof(float);
    float  fv;
    if (nvs_get_blob(h, "batt_cap", &fv, &sz) == ESP_OK && sz == sizeof(float)) {
        s_cache.battery_capacity = fv;
    }
    sz = sizeof(float);
    if (nvs_get_blob(h, "pwr_max", &fv, &sz) == ESP_OK && sz == sizeof(float)) {
        s_cache.power_max_kw = fv;
    }
    sz = sizeof(float);
    if (nvs_get_blob(h, "volt_off", &fv, &sz) == ESP_OK && sz == sizeof(float) &&
        isfinite(fv) && fv >= 0.0f && fv <= 100.0f) {
        s_cache.voltage_offset = fv;
    }
    sz = sizeof(float);
    if (nvs_get_blob(h, "volt_mul", &fv, &sz) == ESP_OK && sz == sizeof(float) &&
        isfinite(fv) && fv >= VOLTAGE_MULTIPLIER_MIN && fv <= VOLTAGE_MULTIPLIER_MAX) {
        s_cache.voltage_multiplier = fv;
    }

    nvs_close(h);
}

/* ---------- deferred NVS writer ----------
 * nvs_commit() stalls for ~100 ms on this board (the flash write suspends the
 * cache on both cores). Every settings toggle used to run it inline on the
 * LVGL thread, freezing the UI and any animation for a tenth of a second.
 *
 * Setters now write through one long-lived handle and kick a low-priority
 * task that does the commit. A slider's burst of changes coalesces into one
 * commit; callbacks still fire synchronously on the caller's thread. The only
 * window in which a power cut can lose the last change is the few ms it takes
 * the writer to run. */
static nvs_handle_t      s_nvs_h;
static bool              s_nvs_open;
static SemaphoreHandle_t s_nvs_lock;
static SemaphoreHandle_t s_nvs_kick;

/* Returns a locked read-write handle; pair every success with nvs_end().
 * Falls back to the pre-deferral open/commit/close behaviour if the mutex or
 * writer task could not be created at boot. */
static bool nvs_begin(nvs_handle_t *h) {
    if (!s_nvs_lock) {
        esp_err_t err = nvs_open(NS, NVS_READWRITE, h);
        if (err != ESP_OK) ESP_LOGW(TAG, "nvs_open RW failed: %s",
                                    esp_err_to_name(err));
        return err == ESP_OK;
    }
    xSemaphoreTake(s_nvs_lock, portMAX_DELAY);
    if (!s_nvs_open) {
        esp_err_t err = nvs_open(NS, NVS_READWRITE, &s_nvs_h);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "nvs_open RW failed: %s", esp_err_to_name(err));
            xSemaphoreGive(s_nvs_lock);
            return false;
        }
        s_nvs_open = true;
    }
    *h = s_nvs_h;
    return true;
}

static void nvs_end(nvs_handle_t h) {
    if (!s_nvs_lock) {
        /* No deferred writer — behave like the old code. */
        esp_err_t err = nvs_commit(h);
        if (err != ESP_OK) ESP_LOGW(TAG, "nvs_commit failed: %s",
                                    esp_err_to_name(err));
        nvs_close(h);
        return;
    }
    if (!s_nvs_kick) {
        /* Writer task missing: commit here, still under the lock. */
        esp_err_t err = nvs_commit(h);
        if (err != ESP_OK) ESP_LOGW(TAG, "nvs_commit failed: %s",
                                    esp_err_to_name(err));
    }
    xSemaphoreGive(s_nvs_lock);
    if (s_nvs_kick) xSemaphoreGive(s_nvs_kick);
}

static void nvs_writer_task(void *arg) {
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_nvs_kick, portMAX_DELAY);
        xSemaphoreTake(s_nvs_lock, portMAX_DELAY);
        esp_err_t err = nvs_commit(s_nvs_h);
        xSemaphoreGive(s_nvs_lock);
        if (err != ESP_OK) ESP_LOGW(TAG, "nvs_commit failed: %s",
                                    esp_err_to_name(err));
    }
}

void settings_init(void) {
    if (s_cache.loaded) return;

    /* Defaults — applied if NVS read misses any key. CAN-related ones come
     * from Kconfig so users who never touch the UI keep current behaviour. */
    s_cache.target_vesc_id    = CONFIG_VESC_CAN_TARGET_ID;
    s_cache.can_speed         = (can_speed_t)CONFIG_VESC_CAN_SPEED_KBPS;
    s_cache.brightness        = 80;
    s_cache.controller_id     = CONFIG_VESC_CAN_CONTROLLER_ID;
    s_cache.battery_capacity  = 15.0f;
    s_cache.battery_calc_mode = BATTERY_CALC_MODE_DIRECT;
    s_cache.show_fps          = true;
    s_cache.wheel_diameter_mm = 200;
    s_cache.motor_poles       = 7;
    s_cache.power_max_kw      = 4.5f;
    s_cache.vesc_emulator     = false;
#ifdef CONFIG_VESC_LINK_DEFAULT_BLE
    s_cache.vesc_link_kind    = VESC_LINK_KIND_BLE;
#else
    s_cache.vesc_link_kind    = VESC_LINK_KIND_CAN;
#endif
    /* Let the link work out whether it is attached to the controller or to an
     * adapter in front of it. Guessing wrong costs a dashboard that connects
     * and then shows nothing, which is exactly what a default should not do. */
    s_cache.vesc_ble_route    = VESC_BLE_ROUTE_AUTO;
    s_cache.aa_autoconnect    = false;
    s_cache.use_imperial      = false;
    s_cache.use_fahrenheit    = false;
    s_cache.second_head_enabled = false;
    s_cache.brightness_gesture_enabled = true;
    s_cache.music_widget_enabled = true;
    s_cache.music_buttons_enabled = true;
    s_cache.second_head_id    = 11;
    s_cache.dashboard_theme   = 0;   /* index into the dashboard-theme registry */
    s_cache.splash_loops      = 1;   /* play the boot splash once; 0 = off */
    s_cache.display_flip      = false;
    s_cache.phone_screen      = 0;   /* the 3-finger gesture shows Android Auto */
    s_cache.voltage_offset    = 0.0f; /* display the real pack voltage */
    s_cache.voltage_multiplier = 1.0f; /* unscaled */

    /* Off-thread NVS commits — see the writer block above. */
    s_nvs_lock = xSemaphoreCreateMutex();
    s_nvs_kick = s_nvs_lock ? xSemaphoreCreateBinary() : NULL;
    if (!(s_nvs_lock && s_nvs_kick &&
          xTaskCreate(nvs_writer_task, "settings_nv", 4096, NULL, 2,
                      NULL) == pdPASS)) {
        ESP_LOGW(TAG, "deferred NVS writer unavailable — committing inline");
        if (s_nvs_kick) {
            vSemaphoreDelete(s_nvs_kick);
            s_nvs_kick = NULL;
        }
    }

    load_from_nvs();
    s_cache.loaded = true;
    ESP_LOGI(TAG, "loaded: can=%d kbps brightness=%u%% target_id=%u ctrl_id=%u",
             (int)s_cache.can_speed, s_cache.brightness,
             s_cache.target_vesc_id, s_cache.controller_id);
}

/* ---------------- getters ---------------- */

uint8_t             settings_get_target_vesc_id(void)    { return s_cache.target_vesc_id; }
can_speed_t         settings_get_can_speed(void)         { return s_cache.can_speed; }
uint8_t             settings_get_screen_brightness(void) { return s_cache.brightness; }
uint8_t             settings_get_controller_id(void)     { return s_cache.controller_id; }
float               settings_get_battery_capacity(void)  { return s_cache.battery_capacity; }
battery_calc_mode_t settings_get_battery_calc_mode(void) { return s_cache.battery_calc_mode; }
bool                settings_get_show_fps(void)          { return s_cache.show_fps; }
uint16_t            settings_get_wheel_diameter_mm(void) { return s_cache.wheel_diameter_mm; }
uint8_t             settings_get_motor_poles(void)       { return s_cache.motor_poles; }
float               settings_get_power_max_kw(void)      { return s_cache.power_max_kw; }
bool                settings_get_vesc_emulator(void)     { return s_cache.vesc_emulator; }
vesc_link_kind_t    settings_get_vesc_link_kind(void)    { return s_cache.vesc_link_kind; }
bool                settings_get_vesc_link_ble(void)     { return s_cache.vesc_link_kind == VESC_LINK_KIND_BLE; }
vesc_ble_route_t    settings_get_vesc_ble_route(void)    { return s_cache.vesc_ble_route; }
bool                settings_get_aa_autoconnect(void)    { return s_cache.aa_autoconnect; }
bool                settings_get_use_imperial(void)      { return s_cache.use_imperial; }
bool                settings_get_use_fahrenheit(void)    { return s_cache.use_fahrenheit; }
bool                settings_get_second_head_enabled(void) { return s_cache.second_head_enabled; }
bool                settings_get_brightness_gesture_enabled(void) { return s_cache.brightness_gesture_enabled; }
bool                settings_get_music_widget_enabled(void) { return s_cache.music_widget_enabled; }
bool                settings_get_music_buttons_enabled(void) { return s_cache.music_buttons_enabled; }
uint8_t             settings_get_second_head_id(void)    { return s_cache.second_head_id; }
uint8_t             settings_get_dashboard_theme(void)   { return s_cache.dashboard_theme; }
uint8_t             settings_get_splash_loops(void)       { return s_cache.splash_loops; }
bool                settings_get_display_flip(void)       { return s_cache.display_flip; }
uint8_t             settings_get_phone_screen(void)       { return s_cache.phone_screen; }
float               settings_get_voltage_offset(void)     { return s_cache.voltage_offset; }
float               settings_get_voltage_multiplier(void) { return s_cache.voltage_multiplier; }

/* ---------------- setters ---------------- */

void settings_set_target_vesc_id(uint8_t id) {
    if (s_cache.target_vesc_id == id) return;
    s_cache.target_vesc_id = id;
    nvs_handle_t h;
    if (nvs_begin(&h)) {
        nvs_set_u8(h, "tgt_vesc_id", id);
        nvs_end(h);
    }
    if (s_target_id_cb) s_target_id_cb(id);
}

void settings_set_can_speed(can_speed_t speed) {
    can_speed_t s = sanitize_can_speed((uint16_t)speed);
    if (s_cache.can_speed == s) return;
    s_cache.can_speed = s;
    nvs_handle_t h;
    if (nvs_begin(&h)) {
        nvs_set_u16(h, "can_kbps", (uint16_t)s);
        nvs_end(h);
    }
    if (s_can_speed_cb) s_can_speed_cb((int)s);
}

void settings_set_screen_brightness(uint8_t brightness) {
    if (brightness > 100) brightness = 100;
    if (s_cache.brightness == brightness) return;
    s_cache.brightness = brightness;
    nvs_handle_t h;
    if (nvs_begin(&h)) {
        nvs_set_u8(h, "brightness", brightness);
        nvs_end(h);
    }
    if (s_brightness_cb) s_brightness_cb(brightness);
}

void settings_set_controller_id(uint8_t id) {
    if (s_cache.controller_id == id) return;
    s_cache.controller_id = id;
    nvs_handle_t h;
    if (nvs_begin(&h)) {
        nvs_set_u8(h, "ctrl_id", id);
        nvs_end(h);
    }
    if (s_controller_id_cb) s_controller_id_cb(id);
}

void settings_set_battery_capacity(float capacity) {
    if (s_cache.battery_capacity == capacity) return;
    s_cache.battery_capacity = capacity;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_blob(h, "batt_cap", &capacity, sizeof(capacity));
    nvs_end(h);
    /* Smart calc keeps a separate remaining-Ah counter; capacity change must
     * trigger a reset so the new full = new capacity. */
    battery_calc_capacity_changed();
}

void settings_set_battery_calc_mode(battery_calc_mode_t mode) {
    if (s_cache.battery_calc_mode == mode) return;
    s_cache.battery_calc_mode = mode;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "batt_calc", (uint8_t)mode);
    nvs_end(h);
}

void settings_set_show_fps(bool show) {
    if (s_cache.show_fps == show) return;
    s_cache.show_fps = show;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "show_fps", show ? 1 : 0);
    nvs_end(h);
}

void settings_set_use_imperial(bool on) {
    if (s_cache.use_imperial == on) return;
    s_cache.use_imperial = on;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "use_imp", on ? 1 : 0);
    nvs_end(h);
}

void settings_set_use_fahrenheit(bool on) {
    if (s_cache.use_fahrenheit == on) return;
    s_cache.use_fahrenheit = on;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "use_fahr", on ? 1 : 0);
    nvs_end(h);
}

void settings_set_second_head_enabled(bool on) {
    if (s_cache.second_head_enabled == on) return;
    s_cache.second_head_enabled = on;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "sh_en", on ? 1 : 0);
    nvs_end(h);
}

void settings_set_brightness_gesture_enabled(bool on) {
    if (s_cache.brightness_gesture_enabled == on) return;
    s_cache.brightness_gesture_enabled = on;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "br_gest_en", on ? 1 : 0);
    nvs_end(h);
}

void settings_set_music_widget_enabled(bool on) {
    if (s_cache.music_widget_enabled == on) return;
    s_cache.music_widget_enabled = on;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "music_wdg", on ? 1 : 0);
    nvs_end(h);
}

void settings_set_music_buttons_enabled(bool on) {
    if (s_cache.music_buttons_enabled == on) return;
    s_cache.music_buttons_enabled = on;
    nvs_handle_t h;
    if (nvs_begin(&h)) {
        nvs_set_u8(h, "music_btn", on ? 1 : 0);
        nvs_end(h);
    }
    if (s_music_buttons_cb) s_music_buttons_cb(on);
}

void settings_set_second_head_id(uint8_t id) {
    if (s_cache.second_head_id == id) return;
    s_cache.second_head_id = id;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "sh_id", id);
    nvs_end(h);
}

void settings_set_dashboard_theme(uint8_t theme) {
    if (s_cache.dashboard_theme == theme) return;
    s_cache.dashboard_theme = theme;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "dash_theme", theme);
    nvs_end(h);
}

void settings_set_splash_loops(uint8_t loops) {
    if (s_cache.splash_loops == loops) return;
    s_cache.splash_loops = loops;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "splash_loops", loops);
    nvs_end(h);
}

void settings_set_phone_screen(uint8_t which) {
    if (which > 1) which = 0;
    if (s_cache.phone_screen == which) return;
    s_cache.phone_screen = which;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "phone_scr", which);
    nvs_end(h);
}

void settings_set_display_flip(bool on) {
    if (s_cache.display_flip == on) return;
    s_cache.display_flip = on;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "disp_flip", on ? 1 : 0);
    nvs_end(h);
}

void settings_set_voltage_offset(float volts) {
    volts = sanitize_voltage_offset(volts);
    if (s_cache.voltage_offset == volts) return;
    s_cache.voltage_offset = volts;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_blob(h, "volt_off", &volts, sizeof(volts));
    nvs_end(h);
}

void settings_set_voltage_multiplier(float multiplier) {
    multiplier = sanitize_voltage_multiplier(multiplier);
    if (fabsf(s_cache.voltage_multiplier - multiplier) < 1e-6f) return;
    s_cache.voltage_multiplier = multiplier;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_blob(h, "volt_mul", &multiplier, sizeof(multiplier));
    nvs_end(h);
}

void settings_set_wheel_diameter_mm(uint16_t diameter_mm) {
    if (s_cache.wheel_diameter_mm == diameter_mm) return;
    s_cache.wheel_diameter_mm = diameter_mm;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u16(h, "wheel_mm", diameter_mm);
    nvs_end(h);
}

void settings_set_wheel_diameter_mm_volatile(uint16_t diameter_mm) {
    if (s_cache.wheel_diameter_mm == diameter_mm) return;
    s_cache.wheel_diameter_mm = diameter_mm;
}

void settings_persist_wheel_diameter_mm(void) {
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u16(h, "wheel_mm", s_cache.wheel_diameter_mm);
    nvs_end(h);
}

void settings_set_motor_poles(uint8_t poles) {
    if (s_cache.motor_poles == poles) return;
    s_cache.motor_poles = poles;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "motor_poles", poles);
    nvs_end(h);
}

void settings_set_power_max_kw(float power_max_kw) {
    if (power_max_kw < 0.1f)  power_max_kw = 0.1f;
    if (power_max_kw > 100.0f) power_max_kw = 100.0f;
    if (s_cache.power_max_kw == power_max_kw) return;
    s_cache.power_max_kw = power_max_kw;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_blob(h, "pwr_max", &power_max_kw, sizeof(power_max_kw));
    nvs_end(h);
}

void settings_set_vesc_emulator(bool on) {
    if (s_cache.vesc_emulator == on) return;
    s_cache.vesc_emulator = on;
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "vesc_sim", on ? 1 : 0);
    nvs_end(h);
}

void settings_set_vesc_link_kind(vesc_link_kind_t kind) {
    if (kind > VESC_LINK_KIND_USB) kind = VESC_LINK_KIND_CAN;
    if (s_cache.vesc_link_kind == kind) return;
    s_cache.vesc_link_kind = kind;
    nvs_handle_t h;
    if (nvs_begin(&h)) {
        nvs_set_u8(h, "link_kind", (uint8_t)kind);
        /* Keep the old bit in sync so a downgrade still sees CAN vs BLE. */
        nvs_set_u8(h, "link_ble", kind == VESC_LINK_KIND_BLE ? 1 : 0);
        nvs_end(h);
    }
    /* Hot-apply: main.c tears the old transport down and brings the new one up. */
    if (s_vesc_link_cb) s_vesc_link_cb(kind);
}

void settings_set_vesc_link_ble(bool on) {
    settings_set_vesc_link_kind(on ? VESC_LINK_KIND_BLE : VESC_LINK_KIND_CAN);
}

void settings_set_vesc_ble_route(vesc_ble_route_t route) {
    if (route > VESC_BLE_ROUTE_CAN) return;
    if (s_cache.vesc_ble_route == route) return;
    s_cache.vesc_ble_route = route;
    nvs_handle_t h;
    if (nvs_begin(&h)) {
        nvs_set_u8(h, "ble_route", (uint8_t)route);
        /* Drop the pre-AUTO key so it can't override the new one on the next
         * boot (load_from_nvs reads it first, by design, for devices that
         * never touched this screen). */
        nvs_erase_key(h, "ble_fwd");
        nvs_end(h);
    }
    vesc_ble_link_route_changed();
}

void settings_set_aa_autoconnect(bool on) {
    if (s_cache.aa_autoconnect == on) return;
    s_cache.aa_autoconnect = on;
    nvs_handle_t h;
    if (nvs_begin(&h)) {
        nvs_set_u8(h, "aa_autocon", on ? 1 : 0);
        nvs_end(h);
    }
    if (s_aa_autoconnect_cb) s_aa_autoconnect_cb(on);
}

/* ---------- debounced (volatile + persist) variants ----------
 * Volatile setters mirror their full counterparts EXCEPT they skip the
 * nvs_set/commit pair. Hot-apply callbacks still fire so the UI gets a
 * live preview (e.g. brightness changes the backlight while dragging).
 * Persist functions just flush the current cache value to NVS — they do
 * not re-fire callbacks. */

void settings_set_target_vesc_id_volatile(uint8_t id) {
    if (s_cache.target_vesc_id == id) return;
    s_cache.target_vesc_id = id;
    if (s_target_id_cb) s_target_id_cb(id);
}

void settings_persist_target_vesc_id(void) {
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "tgt_vesc_id", s_cache.target_vesc_id);
    nvs_end(h);
}

void settings_set_screen_brightness_volatile(uint8_t brightness) {
    if (brightness > 100) brightness = 100;
    if (s_cache.brightness == brightness) return;
    s_cache.brightness = brightness;
    if (s_brightness_cb) s_brightness_cb(brightness);
}

void settings_persist_screen_brightness(void) {
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "brightness", s_cache.brightness);
    nvs_end(h);
}

void settings_set_controller_id_volatile(uint8_t id) {
    if (s_cache.controller_id == id) return;
    s_cache.controller_id = id;
    if (s_controller_id_cb) s_controller_id_cb(id);
}

void settings_persist_controller_id(void) {
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "ctrl_id", s_cache.controller_id);
    nvs_end(h);
}

void settings_set_battery_capacity_volatile(float capacity) {
    if (s_cache.battery_capacity == capacity) return;
    s_cache.battery_capacity = capacity;
    /* Smart-calc reset is a heavy-ish operation but still cheap compared to
     * a flash commit — keep it on the volatile path so the calc tracks the
     * live UI value, otherwise it'd reset 800 ms after the user lets go. */
    battery_calc_capacity_changed();
}

void settings_persist_battery_capacity(void) {
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    float v = s_cache.battery_capacity;
    nvs_set_blob(h, "batt_cap", &v, sizeof(v));
    nvs_end(h);
}

void settings_set_power_max_kw_volatile(float power_max_kw) {
    if (power_max_kw < 0.1f)  power_max_kw = 0.1f;
    if (power_max_kw > 100.0f) power_max_kw = 100.0f;
    s_cache.power_max_kw = power_max_kw;
}

void settings_persist_power_max_kw(void) {
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    float v = s_cache.power_max_kw;
    nvs_set_blob(h, "pwr_max", &v, sizeof(v));
    nvs_end(h);
}

void settings_set_second_head_id_volatile(uint8_t id) {
    if (s_cache.second_head_id == id) return;
    s_cache.second_head_id = id;
}

void settings_persist_second_head_id(void) {
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "sh_id", s_cache.second_head_id);
    nvs_end(h);
}

void settings_set_brightness_gesture_enabled_volatile(bool on) {
    if (s_cache.brightness_gesture_enabled == on) return;
    s_cache.brightness_gesture_enabled = on;
}

void settings_set_music_widget_enabled_volatile(bool on) {
    if (s_cache.music_widget_enabled == on) return;
    s_cache.music_widget_enabled = on;
}

void settings_set_music_buttons_enabled_volatile(bool on) {
    if (s_cache.music_buttons_enabled == on) return;
    s_cache.music_buttons_enabled = on;
    if (s_music_buttons_cb) s_music_buttons_cb(on);
}

void settings_persist_brightness_gesture_enabled(void) {
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "br_gest_en", s_cache.brightness_gesture_enabled ? 1 : 0);
    nvs_end(h);
}

void settings_persist_music_widget_enabled(void) {
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "music_wdg", s_cache.music_widget_enabled ? 1 : 0);
    nvs_end(h);
}

void settings_persist_music_buttons_enabled(void) {
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "music_btn", s_cache.music_buttons_enabled ? 1 : 0);
    nvs_end(h);
}

void settings_set_dashboard_theme_volatile(uint8_t theme) {
    if (s_cache.dashboard_theme == theme) return;
    s_cache.dashboard_theme = theme;
}

void settings_persist_dashboard_theme(void) {
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    nvs_set_u8(h, "dash_theme", s_cache.dashboard_theme);
    nvs_end(h);
}

void settings_set_voltage_offset_volatile(float volts) {
    float v = sanitize_voltage_offset(volts);
    if (s_cache.voltage_offset == v) return;
    s_cache.voltage_offset = v;
}

void settings_persist_voltage_offset(void) {
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    float v = s_cache.voltage_offset;
    nvs_set_blob(h, "volt_off", &v, sizeof(v));
    nvs_end(h);
}

void settings_set_voltage_multiplier_volatile(float multiplier) {
    float m = sanitize_voltage_multiplier(multiplier);
    if (fabsf(s_cache.voltage_multiplier - m) < 1e-6f) return;
    s_cache.voltage_multiplier = m;
}

void settings_persist_voltage_multiplier(void) {
    nvs_handle_t h;
    if (!nvs_begin(&h)) return;
    float m = s_cache.voltage_multiplier;
    nvs_set_blob(h, "volt_mul", &m, sizeof(m));
    nvs_end(h);
}

/* ---------------- wall clock ----------------
 * Pure RTC: settimeofday() on set, time(NULL) on read. Persistence
 * across USB-unplug depends on the vbat_experiment poke (see main.c). */

uint32_t settings_get_clock_secs_of_day(void) {
    return (uint32_t)time(NULL) % 86400u;
}

void settings_set_clock_secs_of_day(uint32_t secs_of_day) {
    secs_of_day %= 86400u;
    struct timeval tv = { .tv_sec = (time_t)secs_of_day, .tv_usec = 0 };
    settimeofday(&tv, NULL);
}

void settings_register_can_speed_cb(settings_can_speed_cb_t cb)         { s_can_speed_cb     = cb; }
void settings_register_brightness_cb(settings_brightness_cb_t cb)       { s_brightness_cb    = cb; }
void settings_register_target_id_cb(settings_target_id_cb_t cb)         { s_target_id_cb     = cb; }
void settings_register_controller_id_cb(settings_controller_id_cb_t cb) { s_controller_id_cb = cb; }
void settings_register_aa_autoconnect_cb(settings_aa_autoconnect_cb_t cb) { s_aa_autoconnect_cb = cb; }
void settings_register_vesc_link_cb(settings_vesc_link_cb_t cb)           { s_vesc_link_cb = cb; }
void settings_register_music_buttons_cb(settings_music_buttons_cb_t cb)  { s_music_buttons_cb = cb; }

/* ---------------- firmware-version info ----------------
 * Pure RAM, no NVS. Race-tolerant in practice: setters fire once at boot
 * from main; getters run on the LVGL task much later. snprintf() guarantees
 * NUL termination so the worst possible race is a torn string read — the
 * label simply re-renders the next time Settings is opened. */

static char s_fw_p4[FW_INFO_MAX] = "";
static char s_fw_bt[FW_INFO_MAX] = "";
static char s_fw_c6[FW_INFO_MAX] = "";

static void fw_info_copy(char *dst, const char *src) {
    if (!src) { dst[0] = '\0'; return; }
    snprintf(dst, FW_INFO_MAX, "%s", src);
}

void fw_info_set_p4(const char *v) { fw_info_copy(s_fw_p4, v); }
void fw_info_set_bt(const char *v) { fw_info_copy(s_fw_bt, v); }
void fw_info_set_c6(const char *v) { fw_info_copy(s_fw_c6, v); }

const char *fw_info_get_p4(void) { return s_fw_p4; }
const char *fw_info_get_bt(void) { return s_fw_bt; }
const char *fw_info_get_c6(void) { return s_fw_c6; }
