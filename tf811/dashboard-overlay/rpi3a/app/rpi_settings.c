#define _DEFAULT_SOURCE
#include "rpi_settings.h"
#include "rpi_fbdev.h"
#include "settings_wrapper.h"
#include "lvgl/lvgl.h"

#include <errno.h>
#include <dirent.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SETTINGS_DIR_DEFAULT  "/vescfs"
#define SETTINGS_PATH_DEFAULT "/vescfs/settings.conf"
#define BACKLIGHT_DIR "/sys/class/backlight"

static const char *settings_path(void)
{
    const char *env = getenv("RPI_SETTINGS_PATH");
    return (env && *env) ? env : SETTINGS_PATH_DEFAULT;
}

static int s_last_backlight_pct = -1;
static int s_last_can_speed_idx = -1;

extern void rpi_vesc_apply_can_bitrate(uint8_t speed_index);

const char *rpi_get_board_model(void)
{
    static char s_model[64];
    static bool s_inited = false;
    if (s_inited) return s_model;
    s_inited = true;

    char raw[128] = {0};
    FILE *f = fopen("/proc/device-tree/model", "r");
    if (f) {
        size_t n = fread(raw, 1, sizeof(raw) - 1, f);
        fclose(f);
        raw[n] = '\0';
        while (n > 0 && (raw[n - 1] == '\0' || raw[n - 1] == '\n' || raw[n - 1] == '\r' || raw[n - 1] == ' ')) {
            raw[--n] = '\0';
        }
    }

    if (strstr(raw, "3 Model A Plus")) {
        snprintf(s_model, sizeof(s_model), "RPi 3A+");
    } else if (strstr(raw, "3 Model B Plus")) {
        snprintf(s_model, sizeof(s_model), "RPi 3B+");
    } else if (strstr(raw, "3 Model B")) {
        snprintf(s_model, sizeof(s_model), "RPi 3B");
    } else if (strstr(raw, "Zero 2 W")) {
        snprintf(s_model, sizeof(s_model), "RPi Zero 2 W");
    } else if (strstr(raw, "4 Model B")) {
        snprintf(s_model, sizeof(s_model), "RPi 4B");
    } else if (strstr(raw, "Raspberry Pi 5")) {
        snprintf(s_model, sizeof(s_model), "RPi 5");
    } else if (raw[0]) {
        char *rev = strstr(raw, " Rev ");
        if (rev) *rev = '\0';
        snprintf(s_model, sizeof(s_model), "%s", raw);
    } else {
        snprintf(s_model, sizeof(s_model), "Raspberry Pi");
    }
    return s_model;
}

/* Standard Linux backlight class. Board wiring/polarity/range are the kernel's job. */
static bool discover_backlight(char *path, size_t cap, int *max)
{
    DIR *d = opendir(BACKLIGHT_DIR);
    if (!d) return false;
    struct dirent *e;
    char chosen[256] = {0};
    const char *selected = getenv("PAL_BACKLIGHT_DEVICE");
    int n = 0;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        if (selected && *selected && strcmp(selected, e->d_name) != 0) continue;
        char p[512];
        snprintf(p, sizeof(p), "%s/%s/max_brightness", BACKLIGHT_DIR, e->d_name);
        FILE *f = fopen(p, "r"); int v = 0;
        if (f) { if (fscanf(f, "%d", &v) != 1) v = 0; fclose(f); }
        if (v <= 0) continue;
        if (!n || strcmp(e->d_name, chosen) < 0) {
            snprintf(chosen, sizeof(chosen), "%s", e->d_name);
            *max = v;
        }
        n++;
    }
    closedir(d);
    if (!n) return false;
    snprintf(path, cap, "%s/%s/brightness", BACKLIGHT_DIR, chosen);
    return true;
}

static void apply_backlight(uint8_t pct)
{
    if (pct > 100) pct = 100;
    if ((int)pct == s_last_backlight_pct) return;
    char path[512]; int max;
    if (!discover_backlight(path, sizeof(path), &max)) return;
    /* TF811: linear 0..100% user scale, never override a lower DT cap.
     * Keep the panel readable at the minimum, even with a zero setting. */
    int raw = (max * (int)pct + 50) / 100;
    if (raw < 1) raw = 1;
    FILE *f = fopen(path, "w");
    if (!f) return;
    int rc = fprintf(f, "%d\n", raw);
    int closed = fclose(f);
    if (rc < 0 || closed != 0) return;
    s_last_backlight_pct = (int)pct;
    fprintf(stderr, "linux_backlight: %s %d/%d (%u%%)\n", path, raw, max, pct);
}

typedef struct {
    uint8_t  target_vesc_id;
    uint8_t  can_speed_index;
    uint8_t  brightness;
    uint8_t  controller_id;
    float    battery_capacity;
    uint8_t  battery_calc_mode;
    bool     show_fps;
    uint16_t wheel_diameter_mm;
    uint8_t  motor_poles;
    float    power_max_kw;
    bool     aa_autoconnect;
    bool     use_imperial;
    bool     use_fahrenheit;
    bool     second_head_enabled;
    uint8_t  second_head_id;
    bool     brightness_gesture_enabled;
    bool     music_widget_enabled;
    bool     music_buttons_enabled;
    uint8_t  dashboard_theme;
    uint8_t  splash_loops;
    bool     display_flip;
    uint8_t  phone_screen;
    bool     vesc_link_ble;
    uint8_t  vesc_ble_route;
    float    voltage_offset;
    float    voltage_multiplier;
} rpi_settings_snap_t;

static rpi_settings_snap_t s_last_saved;
static bool s_have_snap = false;

static void capture_snap(rpi_settings_snap_t *s)
{
    memset(s, 0, sizeof(*s));
    s->target_vesc_id             = settings_wrapper_get_target_vesc_id();
    s->can_speed_index            = settings_wrapper_get_can_speed_index();
    s->brightness                 = settings_wrapper_get_brightness();
    s->controller_id              = settings_wrapper_get_controller_id();
    s->battery_capacity           = settings_wrapper_get_battery_capacity();
    s->battery_calc_mode          = settings_wrapper_get_battery_calc_mode();
    s->show_fps                   = settings_wrapper_get_show_fps();
    s->wheel_diameter_mm          = settings_wrapper_get_wheel_diameter_mm();
    s->motor_poles                = settings_wrapper_get_motor_poles();
    s->power_max_kw               = settings_wrapper_get_power_max_kw();
    s->aa_autoconnect             = settings_wrapper_get_aa_autoconnect();
    s->use_imperial               = settings_wrapper_get_use_imperial();
    s->use_fahrenheit             = settings_wrapper_get_use_fahrenheit();
    s->second_head_enabled        = settings_wrapper_get_second_head_enabled();
    s->second_head_id             = settings_wrapper_get_second_head_id();
    s->brightness_gesture_enabled = settings_wrapper_get_brightness_gesture_enabled();
    s->music_widget_enabled       = settings_wrapper_get_music_widget_enabled();
    s->music_buttons_enabled      = settings_wrapper_get_music_buttons_enabled();
    s->dashboard_theme            = settings_wrapper_get_dashboard_theme();
    s->splash_loops               = settings_wrapper_get_splash_loops();
    s->display_flip               = settings_wrapper_get_display_flip();
    s->phone_screen               = settings_wrapper_get_phone_screen();
    s->vesc_link_ble              = settings_wrapper_get_vesc_link_ble();
    s->vesc_ble_route             = settings_wrapper_get_vesc_ble_route();
    s->voltage_offset             = settings_wrapper_get_voltage_offset();
    s->voltage_multiplier         = settings_wrapper_get_voltage_multiplier();
}

static bool snap_equal(const rpi_settings_snap_t *a, const rpi_settings_snap_t *b)
{
    return memcmp(a, b, sizeof(*a)) == 0;
}

void rpi_settings_load(void)
{
    const char *path = settings_path();
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "rpi_settings: no %s yet (using defaults)\n", path);
        capture_snap(&s_last_saved);
        s_have_snap = true;
        return;
    }

    char line[256];
    int loaded = 0;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;

        if (strcmp(k, "target_vesc_id") == 0)             settings_wrapper_set_target_vesc_id((uint8_t)atoi(v));
        else if (strcmp(k, "can_speed_index") == 0)       settings_wrapper_set_can_speed_index((uint8_t)atoi(v));
        else if (strcmp(k, "brightness") == 0)            settings_wrapper_set_brightness((uint8_t)atoi(v));
        else if (strcmp(k, "controller_id") == 0)         settings_wrapper_set_controller_id((uint8_t)atoi(v));
        else if (strcmp(k, "battery_capacity") == 0)      settings_wrapper_set_battery_capacity(strtof(v, NULL));
        else if (strcmp(k, "battery_calc_mode") == 0)     settings_wrapper_set_battery_calc_mode((uint8_t)atoi(v));
        else if (strcmp(k, "show_fps") == 0)              settings_wrapper_set_show_fps(atoi(v) != 0);
        else if (strcmp(k, "wheel_diameter_mm") == 0)     settings_wrapper_set_wheel_diameter_mm((uint16_t)atoi(v));
        else if (strcmp(k, "motor_poles") == 0)           settings_wrapper_set_motor_poles((uint8_t)atoi(v));
        else if (strcmp(k, "power_max_kw") == 0)          settings_wrapper_set_power_max_kw(strtof(v, NULL));
        else if (strcmp(k, "aa_autoconnect") == 0)        settings_wrapper_set_aa_autoconnect(atoi(v) != 0);
        else if (strcmp(k, "use_imperial") == 0)          settings_wrapper_set_use_imperial(atoi(v) != 0);
        else if (strcmp(k, "use_fahrenheit") == 0)        settings_wrapper_set_use_fahrenheit(atoi(v) != 0);
        else if (strcmp(k, "second_head_enabled") == 0)   settings_wrapper_set_second_head_enabled(atoi(v) != 0);
        else if (strcmp(k, "second_head_id") == 0)        settings_wrapper_set_second_head_id((uint8_t)atoi(v));
        else if (strcmp(k, "brightness_gesture") == 0)    settings_wrapper_set_brightness_gesture_enabled(atoi(v) != 0);
        else if (strcmp(k, "music_widget") == 0)          settings_wrapper_set_music_widget_enabled(atoi(v) != 0);
        else if (strcmp(k, "music_buttons") == 0)         settings_wrapper_set_music_buttons_enabled(atoi(v) != 0);
        else if (strcmp(k, "dashboard_theme") == 0)       settings_wrapper_set_dashboard_theme((uint8_t)atoi(v));
        else if (strcmp(k, "splash_loops") == 0)          settings_wrapper_set_splash_loops((uint8_t)atoi(v));
        else if (strcmp(k, "display_flip") == 0)          settings_wrapper_set_display_flip(atoi(v) != 0);
        else if (strcmp(k, "phone_screen") == 0)          settings_wrapper_set_phone_screen((uint8_t)atoi(v));
        else if (strcmp(k, "vesc_link_ble") == 0)         settings_wrapper_set_vesc_link_ble(atoi(v) != 0);
        else if (strcmp(k, "vesc_ble_route") == 0)        settings_wrapper_set_vesc_ble_route((uint8_t)atoi(v));
        else if (strcmp(k, "voltage_offset") == 0)        settings_wrapper_set_voltage_offset(strtof(v, NULL));
        else if (strcmp(k, "voltage_multiplier") == 0)    settings_wrapper_set_voltage_multiplier(strtof(v, NULL));
        else continue;

        loaded++;
    }
    fclose(f);

    capture_snap(&s_last_saved);
    s_have_snap = true;
    apply_backlight(s_last_saved.brightness);
    rpi_fbdev_set_flip(s_last_saved.display_flip);
    s_last_can_speed_idx = (int)s_last_saved.can_speed_index;
    rpi_vesc_apply_can_bitrate(s_last_saved.can_speed_index);
    fprintf(stderr, "rpi_settings: loaded %d keys from %s (theme=%u, brightness=%u%%, flip=%d)\n",
            loaded, path, s_last_saved.dashboard_theme, s_last_saved.brightness,
            s_last_saved.display_flip ? 1 : 0);
}

void rpi_settings_save_now(void)
{
    rpi_settings_snap_t cur;
    capture_snap(&cur);
    if (s_have_snap && snap_equal(&cur, &s_last_saved)) {
        return;
    }

    const char *path = settings_path();
    char tmp_path[256];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    if (strcmp(path, SETTINGS_PATH_DEFAULT) == 0) {
        mkdir(SETTINGS_DIR_DEFAULT, 0755);
    }
    FILE *f = fopen(tmp_path, "w");
    if (!f) {
        fprintf(stderr, "rpi_settings: open(%s) failed: %s\n", tmp_path, strerror(errno));
        return;
    }

    fprintf(f, "target_vesc_id=%u\n",          cur.target_vesc_id);
    fprintf(f, "can_speed_index=%u\n",         cur.can_speed_index);
    fprintf(f, "brightness=%u\n",              cur.brightness);
    fprintf(f, "controller_id=%u\n",           cur.controller_id);
    fprintf(f, "battery_capacity=%.2f\n",      cur.battery_capacity);
    fprintf(f, "battery_calc_mode=%u\n",       cur.battery_calc_mode);
    fprintf(f, "show_fps=%d\n",                cur.show_fps ? 1 : 0);
    fprintf(f, "wheel_diameter_mm=%u\n",       cur.wheel_diameter_mm);
    fprintf(f, "motor_poles=%u\n",             cur.motor_poles);
    fprintf(f, "power_max_kw=%.2f\n",          cur.power_max_kw);
    fprintf(f, "aa_autoconnect=%d\n",          cur.aa_autoconnect ? 1 : 0);
    fprintf(f, "use_imperial=%d\n",            cur.use_imperial ? 1 : 0);
    fprintf(f, "use_fahrenheit=%d\n",          cur.use_fahrenheit ? 1 : 0);
    fprintf(f, "second_head_enabled=%d\n",     cur.second_head_enabled ? 1 : 0);
    fprintf(f, "second_head_id=%u\n",          cur.second_head_id);
    fprintf(f, "brightness_gesture=%d\n",      cur.brightness_gesture_enabled ? 1 : 0);
    fprintf(f, "music_widget=%d\n",            cur.music_widget_enabled ? 1 : 0);
    fprintf(f, "music_buttons=%d\n",           cur.music_buttons_enabled ? 1 : 0);
    fprintf(f, "dashboard_theme=%u\n",         cur.dashboard_theme);
    fprintf(f, "splash_loops=%u\n",            cur.splash_loops);
    fprintf(f, "display_flip=%d\n",            cur.display_flip ? 1 : 0);
    fprintf(f, "phone_screen=%u\n",            cur.phone_screen);
    fprintf(f, "vesc_link_ble=%d\n",           cur.vesc_link_ble ? 1 : 0);
    fprintf(f, "vesc_ble_route=%u\n",          cur.vesc_ble_route);
    fprintf(f, "voltage_offset=%.2f\n",        cur.voltage_offset);
    fprintf(f, "voltage_multiplier=%.3f\n",    cur.voltage_multiplier);

    fflush(f);
    fsync(fileno(f));
    fclose(f);

    if (rename(tmp_path, path) != 0) {
        fprintf(stderr, "rpi_settings: rename failed: %s\n", strerror(errno));
        return;
    }

    s_last_saved = cur;
    s_have_snap = true;
    fprintf(stderr, "rpi_settings: saved %s (theme=%u)\n", path, cur.dashboard_theme);
}

static void backlight_timer_cb(lv_timer_t *t)
{
    (void)t;
    apply_backlight(settings_wrapper_get_brightness());
    rpi_fbdev_set_flip(settings_wrapper_get_display_flip());
    int cidx = (int)settings_wrapper_get_can_speed_index();
    if (cidx != s_last_can_speed_idx) {
        s_last_can_speed_idx = cidx;
        rpi_vesc_apply_can_bitrate((uint8_t)cidx);
    }
}

static void autosave_timer_cb(lv_timer_t *t)
{
    (void)t;
    rpi_settings_save_now();
}

void rpi_settings_start_autosave(void)
{
    apply_backlight(settings_wrapper_get_brightness());
    lv_timer_create(backlight_timer_cb, 50, NULL);
    lv_timer_create(autosave_timer_cb, 1000, NULL);
}
