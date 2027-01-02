/*
 * Fake firmware backend for the desktop simulator (SIM_SHIM=1).
 *
 * The device-only screens — VESC Config, PAS, Speed sensor, the LISP panel and
 * editor, the realtime viewer — are the ones with the most layout to get
 * wrong, and on the host they used to be replaced by a "this screen is on the
 * device build" placeholder. Here their real code compiles against the
 * firmware's own headers, and this file stands in for the hardware: plausible
 * telemetry, a couple of discoverable BLE sensors, a small LISP panel, and a
 * CAN transport that answers every config request out of the table's own
 * firmware defaults.
 *
 * The point is layout, not fidelity. Anything asynchronous completes from a
 * one-shot LVGL timer rather than instantly, because the screens show a
 * spinner while a request is in flight and an instant callback would hide
 * whatever that state looks like.
 */

#include "lvgl.h"

#include "app_fs.h"
#include "ble_cadence_client.h"
#include "ble_speed_client.h"
#include "ble_vesc_client.h"
#include "vesc_ble_link.h"
#include "vesc_can/can_scan.h"
#include "vesc_can/comm_can.h"
#include "bms_battery.h"
#include "pas.h"
#include "speed_sensor.h"
#include "vesc_odo_persist.h"
#include "vesc_can/vesc_io_data.h"
#include "vesc_can/vesc_lisp_code.h"
#include "vesc_can/vesc_lisp_panel.h"
#include "vesc_can/vesc_rt_data.h"
#include "vesc_config/vesc_config.h"
#include "vesc_config/vesc_config_serdes.h"
#include "vesc_config/vesc_config_types.h"
#include "vesc_ui.h"
#include "custom.h"
#include "dashboard_theme.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- helpers */

/* Run fn(arg) after `ms` of LVGL time, once. The screens are written against
 * an asynchronous backend; calling their completion callback inline would
 * re-enter them from inside their own request call. */
typedef void (*sim_later_fn)(void *);

typedef struct {
    sim_later_fn fn;
    void        *arg;
} sim_later_t;

static void sim_later_cb(lv_timer_t *t)
{
    sim_later_t *l = (sim_later_t *)t->user_data;
    sim_later_fn fn = l->fn;
    void *arg = l->arg;
    free(l);
    lv_timer_del(t);
    if (fn) fn(arg);
}

static void sim_later(sim_later_fn fn, void *arg, uint32_t ms)
{
    sim_later_t *l = malloc(sizeof *l);
    if (!l) return;
    l->fn = fn; l->arg = arg;
    lv_timer_t *t = lv_timer_create(sim_later_cb, ms ? ms : 1, l);
    lv_timer_set_repeat_count(t, 1);
}

/* A slow wobble, so live readouts are not all zeroes in a screenshot. */
static float wobble(float base, float amp, float period_s)
{
    float t = (float)lv_tick_get() / 1000.0f;
    return base + amp * sinf(t * 6.2831853f / period_s);
}

/* ------------------------------------------------------------------ app_fs */

void        app_fs_ensure(void) { }
int         app_fs_state(void) { return 1; }        /* APP_FS_MOUNTED */
bool        app_fs_ready(void) { return true; }
const char *app_fs_base(void) { return "/vescfs"; }

/* ------------------------------------------------------- dev_settings slice */

bool settings_get_vesc_emulator(void) { return false; }

/* ------------------------------------------------------------------ vesc_ui */

lv_obj_t *vesc_ui_get_screen(void)
{
    lv_obj_t *s = dashboard_theme_active_screen();
    return s ? s : lv_scr_act();
}

void vesc_ui_init(void) { }

/* -------------------------------------------------------------- PAS + speed */

#include "rpi_vesc.h"
#include "rpi_tick.h"
#include "settings_wrapper.h"
#include "pal_capabilities.h"
#include "vesc_can/buffer.h"
#include "vesc_can/crc.h"
#include <errno.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#ifndef COMM_CUSTOM_APP_DATA
#define COMM_CUSTOM_APP_DATA 36
#endif

#define PAS_CONF_PATH     "/vescfs/pas.conf"
#define PAS_CONF_TMP_PATH "/vescfs/pas.conf.tmp"

static pas_settings_t s_pas = {
    .enabled = false, .reverse = false, .level = 1, .level_count = 5,
    .max_current_a = 42.0f, .mode = 1 /* PROPORTIONAL */,
    .start_delay_ms = 250, .start_current_pct = 40, .ramp_up_aps = 25.0f,
    .stop_delay_ms = 400, .min_cadence_rpm = 20, .full_cadence_rpm = 75,
};
static bool        s_pas_inited = false;
static float       s_pas_assist_a = 0.0f;
static bool        s_pas_sent_zero = true;
static uint32_t    s_pas_pedal_start_ms = 0;
static uint32_t    s_pas_last_pedal_ms  = 0;
static uint32_t    s_pas_last_tick_ms   = 0;
static lv_timer_t *s_pas_timer = NULL;

static bool s_spd_ble = false;
static float s_trip_km = 0.0f, s_odo_km = 0.0f;

static void pas_save_conf(void)
{
    FILE *f = fopen(PAS_CONF_TMP_PATH, "w");
    if (!f) return;
    fprintf(f, "enabled=%d\n", s_pas.enabled ? 1 : 0);
    fprintf(f, "reverse=%d\n", s_pas.reverse ? 1 : 0);
    fprintf(f, "level=%u\n", (unsigned)s_pas.level);
    fprintf(f, "level_count=%u\n", (unsigned)s_pas.level_count);
    fprintf(f, "max_current_a=%.2f\n", s_pas.max_current_a);
    fprintf(f, "mode=%u\n", (unsigned)s_pas.mode);
    fprintf(f, "start_delay_ms=%u\n", (unsigned)s_pas.start_delay_ms);
    fprintf(f, "start_current_pct=%u\n", (unsigned)s_pas.start_current_pct);
    fprintf(f, "ramp_up_aps=%.2f\n", s_pas.ramp_up_aps);
    fprintf(f, "stop_delay_ms=%u\n", (unsigned)s_pas.stop_delay_ms);
    fprintf(f, "min_cadence_rpm=%u\n", (unsigned)s_pas.min_cadence_rpm);
    fprintf(f, "full_cadence_rpm=%u\n", (unsigned)s_pas.full_cadence_rpm);
    fclose(f);
    rename(PAS_CONF_TMP_PATH, PAS_CONF_PATH);
}

static void pas_load_conf(void)
{
    FILE *f = fopen(PAS_CONF_PATH, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        if (strcmp(k, "enabled") == 0)                s_pas.enabled = (atoi(v) != 0);
        else if (strcmp(k, "reverse") == 0)           s_pas.reverse = (atoi(v) != 0);
        else if (strcmp(k, "level") == 0)             s_pas.level = (uint8_t)atoi(v);
        else if (strcmp(k, "level_count") == 0)       s_pas.level_count = (uint8_t)atoi(v);
        else if (strcmp(k, "max_current_a") == 0)     s_pas.max_current_a = strtof(v, NULL);
        else if (strcmp(k, "mode") == 0)              s_pas.mode = (uint8_t)atoi(v);
        else if (strcmp(k, "start_delay_ms") == 0)    s_pas.start_delay_ms = (uint16_t)atoi(v);
        else if (strcmp(k, "start_current_pct") == 0) s_pas.start_current_pct = (uint8_t)atoi(v);
        else if (strcmp(k, "ramp_up_aps") == 0)       s_pas.ramp_up_aps = strtof(v, NULL);
        else if (strcmp(k, "stop_delay_ms") == 0)     s_pas.stop_delay_ms = (uint16_t)atoi(v);
        else if (strcmp(k, "min_cadence_rpm") == 0)   s_pas.min_cadence_rpm = (uint16_t)atoi(v);
        else if (strcmp(k, "full_cadence_rpm") == 0)  s_pas.full_cadence_rpm = (uint16_t)atoi(v);
    }
    fclose(f);
    if (s_pas.level_count < 1) s_pas.level_count = 5;
    if (s_pas.level > s_pas.level_count) s_pas.level = s_pas.level_count;
}

static void pas_tick_cb(lv_timer_t *t)
{
    (void)t;
    uint32_t now = rpi_tick_ms();
    float dt_s = (s_pas_last_tick_ms > 0) ? ((float)(now - s_pas_last_tick_ms) / 1000.0f) : 0.05f;
    if (dt_s < 0.01f) dt_s = 0.01f;
    if (dt_s > 0.25f) dt_s = 0.25f;
    s_pas_last_tick_ms = now;

    ble_cadence_state_t st;
    ble_cadence_get(&st);

    bool active = s_pas.enabled && s_pas.level > 0 && s_pas.level_count > 0 &&
                  st.connected && st.age_ms < 2000U;
    float target_a = 0.0f;

    if (active) {
        float rpm = (float)st.centi_rpm / 100.0f;
        if (s_pas.reverse) rpm = -rpm;

        if (rpm >= (float)s_pas.min_cadence_rpm) {
            if (s_pas_pedal_start_ms == 0) s_pas_pedal_start_ms = now;
            s_pas_last_pedal_ms = now;
            if ((now - s_pas_pedal_start_ms) >= s_pas.start_delay_ms) {
                float lvl_frac = (float)s_pas.level / (float)s_pas.level_count;
                if (lvl_frac > 1.0f) lvl_frac = 1.0f;
                float cap_a = s_pas.max_current_a * lvl_frac;
                if (s_pas.mode == PAS_MODE_SWITCH) {
                    target_a = cap_a;
                } else {
                    float span = (float)s_pas.full_cadence_rpm - (float)s_pas.min_cadence_rpm;
                    float frac = (span > 1.0f) ? ((rpm - (float)s_pas.min_cadence_rpm) / span) : 1.0f;
                    if (frac < 0.15f) frac = 0.15f;
                    if (frac > 1.0f)  frac = 1.0f;
                    target_a = cap_a * frac;
                }
            }
        } else {
            s_pas_pedal_start_ms = 0;
            if (s_pas_assist_a > 0.05f && s_pas_last_pedal_ms > 0 &&
                (now - s_pas_last_pedal_ms) < s_pas.stop_delay_ms) {
                target_a = s_pas_assist_a;
            }
        }
    } else {
        s_pas_pedal_start_ms = 0;
        s_pas_last_pedal_ms  = 0;
    }

    if (target_a > 0.05f) {
        if (s_pas_assist_a < 0.05f) {
            float kick = target_a * ((float)s_pas.start_current_pct / 100.0f);
            s_pas_assist_a = (kick > target_a) ? target_a : kick;
        } else if (s_pas_assist_a < target_a) {
            float step = (s_pas.ramp_up_aps > 0.5f ? s_pas.ramp_up_aps : 25.0f) * dt_s;
            s_pas_assist_a += step;
            if (s_pas_assist_a > target_a) s_pas_assist_a = target_a;
        } else {
            s_pas_assist_a = target_a;
        }
        vesc_lisp_panel_set_pas(s_pas_assist_a);
        s_pas_sent_zero = false;
    } else {
        s_pas_assist_a = 0.0f;
        if (!s_pas_sent_zero) {
            vesc_lisp_panel_set_pas(0.0f);
            s_pas_sent_zero = true;
        }
    }
}

void pas_init(void)
{
    if (s_pas_inited) return;
    s_pas_inited = true;
    pas_load_conf();
    if (!s_pas_timer) {
        s_pas_timer = lv_timer_create(pas_tick_cb, 50, NULL);
    }
}

void pas_get_settings(pas_settings_t *out)
{
    if (!s_pas_inited) pas_init();
    if (out) *out = s_pas;
}

void pas_set_settings(const pas_settings_t *s)
{
    if (!s_pas_inited) pas_init();
    if (!s) return;
    s_pas = *s;
    if (s_pas.level_count < 1) s_pas.level_count = 5;
    if (s_pas.level > s_pas.level_count) s_pas.level = s_pas.level_count;
    pas_save_conf();
}

void pas_set_enabled(bool en)
{
    if (!s_pas_inited) pas_init();
    s_pas.enabled = en;
    pas_save_conf();
}

void pas_set_level(uint8_t lvl)
{
    if (!s_pas_inited) pas_init();
    if (lvl > s_pas.level_count) lvl = s_pas.level_count;
    s_pas.level = lvl;
    pas_save_conf();
}

void pas_sensor_select(const uint8_t addr[6], uint8_t t)
{
    ble_cadence_bind(addr, t);
}

void pas_sensor_forget(void)
{
    ble_cadence_forget();
}

void pas_get_telem(pas_telem_t *out)
{
    if (!out) return;
    if (!s_pas_inited) pas_init();
    memset(out, 0, sizeof *out);
    ble_cadence_state_t st;
    ble_cadence_get(&st);
    out->sensor_bound     = st.bound;
    out->sensor_connected = st.connected;
    out->scanning         = st.scanning;
    out->centi_rpm        = (st.age_ms < 2500U) ? st.centi_rpm : 0;
    out->battery          = st.battery;
    out->assist_a         = s_pas_assist_a;
}

/* ------------------------------------------- BLE Wheel Speed Sensor (CSC 0x1816 / 0x2A5B) */

#define SPD_CONF_PATH     "/vescfs/speed_sensor.conf"
#define SPD_CONF_TMP_PATH "/vescfs/speed_sensor.conf.tmp"

static bool        s_spd_inited = false;
static double      s_spd_trip_m = 0.0;
static double      s_spd_odo_m  = 0.0;
static double      s_spd_saved_odo_m = 0.0;
static uint64_t    s_spd_last_revs = 0;
static float       s_spd_kmh = 0.0f;
static lv_timer_t *s_spd_timer = NULL;

static void spd_save_conf(void)
{
    FILE *f = fopen(SPD_CONF_TMP_PATH, "w");
    if (!f) return;
    fprintf(f, "source_ble=%d\n", s_spd_ble ? 1 : 0);
    fprintf(f, "trip_m=%.1f\n", s_spd_trip_m);
    fprintf(f, "odo_m=%.1f\n", s_spd_odo_m);
    fclose(f);
    rename(SPD_CONF_TMP_PATH, SPD_CONF_PATH);
    s_spd_saved_odo_m = s_spd_odo_m;
}

static void spd_load_conf(void)
{
    FILE *f = fopen(SPD_CONF_PATH, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        if (strcmp(line, "source_ble") == 0)  s_spd_ble    = (atoi(eq + 1) != 0);
        else if (strcmp(line, "trip_m") == 0) s_spd_trip_m = strtod(eq + 1, NULL);
        else if (strcmp(line, "odo_m") == 0)  s_spd_odo_m  = strtod(eq + 1, NULL);
    }
    fclose(f);
    s_spd_saved_odo_m = s_spd_odo_m;
}

static void spd_tick_cb(lv_timer_t *t)
{
    (void)t;
    ble_speed_state_t st;
    ble_speed_get(&st);

    uint16_t dia_mm = settings_wrapper_get_wheel_diameter_mm();
    if (dia_mm < 100) dia_mm = 622;
    double circ_m = ((double)dia_mm / 1000.0) * 3.14159265358979;

    if (st.total_revs > s_spd_last_revs) {
        uint64_t drevs = st.total_revs - s_spd_last_revs;
        s_spd_last_revs = st.total_revs;
        if (drevs < 5000ULL) {
            double dm = (double)drevs * circ_m;
            s_spd_trip_m += dm;
            s_spd_odo_m  += dm;
            if (s_spd_odo_m - s_spd_saved_odo_m >= 100.0) {
                spd_save_conf();
            }
        }
    }

    if (st.connected && st.rev_age_ms < 2500U && st.last_delta_revs > 0 && st.last_delta_1024 > 0) {
        double dt_s = (double)st.last_delta_1024 / 1024.0;
        double mps  = ((double)st.last_delta_revs * circ_m) / dt_s;
        float kmh   = (float)(mps * 3.6);
        s_spd_kmh   = (kmh >= 0.0f && kmh < 200.0f) ? kmh : 0.0f;
    } else {
        s_spd_kmh = 0.0f;
    }
}

void speed_sensor_init(void)
{
    if (s_spd_inited) return;
    s_spd_inited = true;
    spd_load_conf();
    if (!s_spd_timer) {
        s_spd_timer = lv_timer_create(spd_tick_cb, 100, NULL);
    }
}

bool speed_source_is_ble(void)
{
    if (!s_spd_inited) speed_sensor_init();
    return s_spd_ble;
}

void speed_sensor_set_source(bool ble)
{
    if (!s_spd_inited) speed_sensor_init();
    s_spd_ble = ble;
    spd_save_conf();
}

float speed_sensor_get_kmh(void) { return s_spd_kmh; }

bool speed_sensor_is_fresh(void)
{
    ble_speed_state_t st;
    ble_speed_get(&st);
    return st.connected && st.age_ms < 5000U;
}

float speed_sensor_get_trip_km(void) { return (float)(s_spd_trip_m / 1000.0); }
float speed_sensor_get_odometer_km(void) { return (float)(s_spd_odo_m / 1000.0); }

void speed_sensor_trip_reset(void)
{
    s_spd_trip_m = 0.0;
    spd_save_conf();
}

void speed_sensor_set_odometer_km(float km)
{
    if (km < 0.0f || !isfinite(km)) return;
    s_spd_odo_m = (double)km * 1000.0;
    spd_save_conf();
}

void speed_sensor_select(const uint8_t a[6], uint8_t t)
{
    ble_speed_bind(a, t);
}

void speed_sensor_forget(void)
{
    ble_speed_forget();
}

void speed_sensor_get_telem(speed_telem_t *out)
{
    if (!out) return;
    if (!s_spd_inited) speed_sensor_init();
    memset(out, 0, sizeof *out);
    ble_speed_state_t st;
    ble_speed_get(&st);
    out->source_ble       = s_spd_ble;
    out->sensor_bound     = st.bound;
    out->sensor_connected = st.connected;
    out->scanning         = st.scanning;
    out->fresh            = st.connected && st.age_ms < 5000U;
    out->kmh              = s_spd_kmh;
    out->trip_km          = (float)(s_spd_trip_m / 1000.0);
    out->odo_km           = (float)(s_spd_odo_m / 1000.0);
    out->battery          = st.battery;
}

/* BLE Central clients (JK-BMS, VESC BLE, PAS, Speed) live in rpi_ble_central.c */

/* ------------------------------------------------------ VESC live telemetry (real) */

static vesc_setup_values_t s_rt;

const vesc_setup_values_t *vesc_rt_data_get_latest(void)
{
    rpi_vesc_fill_setup_values(&s_rt);
    return &s_rt;
}

bool     vesc_rt_data_is_fresh(void) { return rpi_vesc_is_connected(); }
void     vesc_rt_data_init(uint8_t id, uint32_t ms) { (void)id; (void)ms; }
void     vesc_rt_data_start(void) { }
void     vesc_rt_data_stop(void) { }
void     vesc_rt_data_request(void) { }
float    vesc_rt_data_get_speed_kmh(void) { float spd = 0.0f; rpi_vesc_get_hud(&spd, NULL, NULL, NULL); return spd; }
float    vesc_rt_data_get_trip_km(void) { extern float rpi_trip_get_km(void); return rpi_trip_get_km(); }
float    vesc_rt_data_get_odometer_km(void) { return odo_persist_get_km(); }
float    vesc_rt_data_get_efficiency_whkm(void)
{
    rpi_vesc_fill_setup_values(&s_rt);
    float km = s_rt.tachometer_abs / 1000.0f;
    float wh = s_rt.watt_hours - s_rt.watt_hours_charged;
    return (km > 0.05f && wh > 0.0f) ? (wh / km) : 0.0f;
}
float    vesc_rt_data_get_amp_hours(void) { rpi_vesc_fill_setup_values(&s_rt); return s_rt.amp_hours; }
uint32_t vesc_rt_data_get_uptime_ms(void) { rpi_vesc_fill_setup_values(&s_rt); return s_rt.uptime_ms; }

/* ------------------------------------------------ Odometer persistence (/vescfs/odometer.conf) */

#define ODO_CONF_PATH     "/vescfs/odometer.conf"
#define ODO_CONF_TMP_PATH "/vescfs/odometer.conf.tmp"

static pthread_mutex_t s_odo_lock = PTHREAD_MUTEX_INITIALIZER;
static bool            s_odo_loaded = false;
static bool            s_odo_has_base = false;
static uint32_t        s_odo_m = 0;
static uint32_t        s_saved_odo_m = 0;
static double          s_vesc_trip_m = 0.0;
static double          s_saved_trip_m = 0.0;
static double          s_vesc_trip_ah = 0.0;
static bool            s_have_last_tach = false;
static float           s_last_tach_m = 0.0f;
static float           s_last_net_ah = 0.0f;
static bool            s_have_last_vesc_odo = false;
static uint32_t        s_last_vesc_odo_m = 0;

static void odo_save_locked(void)
{
    FILE *f = fopen(ODO_CONF_TMP_PATH, "w");
    if (!f) return;
    fprintf(f, "odo_m=%u\n", (unsigned)s_odo_m);
    fprintf(f, "trip_m=%.1f\n", s_vesc_trip_m);
    fprintf(f, "trip_ah=%.4f\n", s_vesc_trip_ah);
    fclose(f);
    rename(ODO_CONF_TMP_PATH, ODO_CONF_PATH);
    s_saved_odo_m = s_odo_m;
    s_saved_trip_m = s_vesc_trip_m;
}

static void odo_load_locked(void)
{
    if (s_odo_loaded) return;
    s_odo_loaded = true;
    FILE *f = fopen(ODO_CONF_PATH, "r");
    if (!f) return;
    char line[64];
    while (fgets(line, sizeof(line), f)) {
        unsigned val = 0;
        double dval = 0.0;
        if (sscanf(line, "odo_m=%u", &val) == 1) {
            s_odo_m = (uint32_t)val;
            s_saved_odo_m = s_odo_m;
            s_odo_km = (float)s_odo_m / 1000.0f;
            s_odo_has_base = true;
        } else if (sscanf(line, "trip_m=%lf", &dval) == 1 && dval >= 0.0) {
            s_vesc_trip_m = dval;
            s_saved_trip_m = dval;
            s_trip_km = (float)(dval / 1000.0);
        } else if (sscanf(line, "trip_ah=%lf", &dval) == 1 && isfinite(dval)) {
            s_vesc_trip_ah = dval;
        }
    }
    fclose(f);
}

void rpi_trip_update(float vesc_tach_abs_m, float vesc_net_ah)
{
    if (!isfinite(vesc_tach_abs_m) || vesc_tach_abs_m < 0.0f) return;
    pthread_mutex_lock(&s_odo_lock);
    odo_load_locked();
    if (s_have_last_tach) {
        if (vesc_tach_abs_m >= s_last_tach_m) {
            float dm = vesc_tach_abs_m - s_last_tach_m;
            if (dm < 5000.0f) {
                s_vesc_trip_m += (double)dm;
                s_trip_km = (float)(s_vesc_trip_m / 1000.0);
            }
            if (isfinite(vesc_net_ah)) {
                float dah = vesc_net_ah - s_last_net_ah;
                if (fabsf(dah) < 20.0f) {
                    s_vesc_trip_ah += (double)dah;
                }
            }
            if (s_vesc_trip_m - s_saved_trip_m >= 100.0) {
                odo_save_locked();
            }
        }
        /* If VESC rebooted (vesc_tach_abs_m dropped below s_last_tach_m),
         * re-baseline both tach and net_ah so trip distance & Ah stay in sync. */
    }
    s_last_tach_m = vesc_tach_abs_m;
    if (isfinite(vesc_net_ah)) s_last_net_ah = vesc_net_ah;
    s_have_last_tach = true;
    pthread_mutex_unlock(&s_odo_lock);
}

float rpi_trip_get_km(void)
{
    pthread_mutex_lock(&s_odo_lock);
    odo_load_locked();
    float km = (float)(s_vesc_trip_m / 1000.0);
    pthread_mutex_unlock(&s_odo_lock);
    return km;
}

float rpi_trip_get_ah(void)
{
    pthread_mutex_lock(&s_odo_lock);
    odo_load_locked();
    float ah = (float)s_vesc_trip_ah;
    pthread_mutex_unlock(&s_odo_lock);
    return ah;
}

void rpi_trip_reset(void)
{
    pthread_mutex_lock(&s_odo_lock);
    odo_load_locked();
    s_vesc_trip_m = 0.0;
    s_vesc_trip_ah = 0.0;
    s_trip_km = 0.0f;
    odo_save_locked();
    pthread_mutex_unlock(&s_odo_lock);
}

void odo_persist_init(void)
{
    pthread_mutex_lock(&s_odo_lock);
    odo_load_locked();
    pthread_mutex_unlock(&s_odo_lock);
}

void odo_persist_seed_m(uint32_t odo_m)
{
    pthread_mutex_lock(&s_odo_lock);
    odo_load_locked();
    if (!s_odo_has_base && odo_m > 0U) {
        s_odo_m = odo_m;
        s_odo_km = (float)s_odo_m / 1000.0f;
        s_odo_has_base = true;
        odo_save_locked();
    }
    pthread_mutex_unlock(&s_odo_lock);
}

void odo_persist_update(uint32_t vesc_odometer_m)
{
    pthread_mutex_lock(&s_odo_lock);
    odo_load_locked();
    if (!s_odo_has_base && vesc_odometer_m > 0U) {
        s_odo_m = vesc_odometer_m;
        s_odo_km = (float)s_odo_m / 1000.0f;
        s_odo_has_base = true;
        odo_save_locked();
    } else if (s_have_last_vesc_odo && vesc_odometer_m > s_last_vesc_odo_m) {
        uint32_t delta = vesc_odometer_m - s_last_vesc_odo_m;
        if (delta < 50000U) {
            s_odo_m += delta;
            s_odo_km = (float)s_odo_m / 1000.0f;
            if (s_odo_m - s_saved_odo_m >= 100U) {
                odo_save_locked();
            }
        }
    }
    if (vesc_odometer_m > 0U || s_have_last_vesc_odo) {
        s_last_vesc_odo_m = vesc_odometer_m;
        s_have_last_vesc_odo = true;
    }
    pthread_mutex_unlock(&s_odo_lock);
}

uint32_t odo_persist_get_m(void)
{
    pthread_mutex_lock(&s_odo_lock);
    odo_load_locked();
    uint32_t m = s_odo_m;
    pthread_mutex_unlock(&s_odo_lock);
    return m;
}

float odo_persist_get_km(void)
{
    return (float)odo_persist_get_m() / 1000.0f;
}

bool odo_persist_has_base(void)
{
    pthread_mutex_lock(&s_odo_lock);
    odo_load_locked();
    bool b = s_odo_has_base;
    pthread_mutex_unlock(&s_odo_lock);
    return b;
}

void odo_persist_set_km(float km)
{
    if (km < 0.0f || !isfinite(km)) return;
    pthread_mutex_lock(&s_odo_lock);
    odo_load_locked();
    s_odo_m = (uint32_t)(km * 1000.0f + 0.5f);
    s_odo_km = (float)s_odo_m / 1000.0f;
    s_odo_has_base = true;
    odo_save_locked();
    pthread_mutex_unlock(&s_odo_lock);
}

bool odo_persist_checkpoint_due(void) { return false; }
void odo_persist_checkpoint_taken(void) { }

/* --------------------------------------------------- VESC IO data (ADC / PPM for Realtime) */

static pthread_mutex_t s_io_lock = PTHREAD_MUTEX_INITIALIZER;
static vesc_io_data_t  s_io;
static vesc_io_data_t  s_io_snap;
static volatile bool   s_io_active = false;

void vesc_io_data_init(uint8_t id, uint32_t ms)
{
    (void)id; (void)ms;
    pthread_mutex_lock(&s_io_lock);
    memset(&s_io, 0, sizeof s_io);
    s_io_active = false;
    pthread_mutex_unlock(&s_io_lock);
}

void vesc_io_data_set_active(bool on) { s_io_active = on; }
bool vesc_io_data_is_active(void) { return s_io_active; }

void vesc_io_data_loop(void)
{
    if (!s_io_active) return;
    uint8_t cmd1 = 32; /* COMM_GET_DECODED_ADC */
    uint8_t cmd2 = 31; /* COMM_GET_DECODED_PPM */
    rpi_vesc_send_payload(&cmd1, 1, false);
    rpi_vesc_send_payload(&cmd2, 1, false);
}

void vesc_io_data_process_response(const uint8_t *data, unsigned int len)
{
    if (!data || len < 1) return;
    int32_t ind = 1;
    uint32_t now = rpi_tick_ms();
    pthread_mutex_lock(&s_io_lock);
    if (data[0] == 32 /* COMM_GET_DECODED_ADC */ && ind + 16 <= (int)len) {
        s_io.adc1         = buffer_get_float32(data, 1e6f, &ind);
        s_io.adc1_voltage = buffer_get_float32(data, 1e6f, &ind);
        s_io.adc2         = buffer_get_float32(data, 1e6f, &ind);
        s_io.adc2_voltage = buffer_get_float32(data, 1e6f, &ind);
        s_io.adc_rx_time  = now;
    } else if (data[0] == 31 /* COMM_GET_DECODED_PPM */ && ind + 8 <= (int)len) {
        s_io.ppm         = buffer_get_float32(data, 1e6f, &ind);
        s_io.ppm_ms      = buffer_get_float32(data, 1e6f, &ind);
        s_io.ppm_rx_time = now;
    }
    pthread_mutex_unlock(&s_io_lock);
}

bool vesc_io_data_is_fresh(void)
{
    uint32_t now = rpi_tick_ms();
    pthread_mutex_lock(&s_io_lock);
    bool fresh = (s_io.adc_rx_time != 0 && (now - s_io.adc_rx_time) < 3000U) ||
                 (s_io.ppm_rx_time != 0 && (now - s_io.ppm_rx_time) < 3000U);
    pthread_mutex_unlock(&s_io_lock);
    return fresh;
}

const vesc_io_data_t *vesc_io_data_get_latest(void)
{
    pthread_mutex_lock(&s_io_lock);
    s_io_snap = s_io;
    pthread_mutex_unlock(&s_io_lock);
    return &s_io_snap;
}

/* ----------------------------------------------------- LISP panel + dash (COMM_CUSTOM_APP_DATA) */

static pthread_mutex_t s_vlp_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t         s_vlp_target = 0;
static vlp_model_t     s_vlp_model;
static bool            s_vlp_have_ui = false;
static vlp_dash_t      s_vlp_dash;
static uint32_t        s_vlp_dash_rx_ms = 0;
static volatile bool   s_vlp_enabled = false;
static volatile bool   s_vlp_paused = false;

typedef struct { uint8_t id; float value; } rpi_vlp_action_t;
#define RPI_VLP_Q_CAP 8
static rpi_vlp_action_t s_vlp_q[RPI_VLP_Q_CAP];
static int              s_vlp_q_head = 0, s_vlp_q_tail = 0;

static inline uint8_t vlp_target_id(void)
{
    return s_vlp_target ? s_vlp_target : settings_wrapper_get_target_vesc_id();
}

static void vlp_send_req(uint8_t msg, uint8_t ctrl_id, float value, bool has_action)
{
    uint8_t buf[16];
    int32_t ind = 0;
    buf[ind++] = COMM_CUSTOM_APP_DATA;
    buf[ind++] = VLP_MAGIC0;
    buf[ind++] = VLP_MAGIC1;
    buf[ind++] = msg;
    /* 255 asks LISP to return the response on the original transport.
     * A board without local CAN cannot receive an addressed CAN reply. */
    buf[ind++] = pal_has_cap(PAL_CAP_CAN) ? settings_wrapper_get_controller_id() : 255;
    if (has_action) {
        buf[ind++] = ctrl_id;
        buffer_append_float32(buf, value, VLP_SCALE, &ind);
    }
    rpi_vesc_send_payload_to(vlp_target_id(), buf, (size_t)ind, false);
}

static void vlp_parse_ui_desc(const uint8_t *data, unsigned int len, int32_t ind)
{
    static vlp_model_t m;
    memset(&m, 0, sizeof(m));
    if (ind + 2 > (int)len) return;
    m.version = data[ind++];
    uint8_t count = data[ind++];

    for (uint8_t i = 0; i < count && m.count < VLP_MAX_CTRLS; i++) {
        if (ind + 2 > (int)len) break;
        vlp_ctrl_t *c = &m.ctrl[m.count];
        c->id   = data[ind++];
        c->type = data[ind++];
        buffer_get_string(data, (int)len, c->label, sizeof(c->label), &ind);

        switch (c->type) {
        case VLP_CTRL_TOGGLE:
            if (ind + 1 > (int)len) return;
            c->value = data[ind++] ? 1.0f : 0.0f;
            break;
        case VLP_CTRL_BUTTON:
            break;
        case VLP_CTRL_NUMBER:
            if (ind + 16 > (int)len) return;
            c->vmin  = buffer_get_float32(data, VLP_SCALE, &ind);
            c->vmax  = buffer_get_float32(data, VLP_SCALE, &ind);
            c->vstep = buffer_get_float32(data, VLP_SCALE, &ind);
            c->value = buffer_get_float32(data, VLP_SCALE, &ind);
            buffer_get_string(data, (int)len, c->suffix, sizeof(c->suffix), &ind);
            break;
        case VLP_CTRL_LABEL:
            if (ind + 4 > (int)len) return;
            c->value = buffer_get_float32(data, VLP_SCALE, &ind);
            buffer_get_string(data, (int)len, c->suffix, sizeof(c->suffix), &ind);
            break;
        default:
            goto commit;
        }
        m.count++;
    }

commit:
    pthread_mutex_lock(&s_vlp_lock);
    uint32_t ui = s_vlp_model.ui_epoch, st = s_vlp_model.state_epoch;
    s_vlp_model = m;
    s_vlp_model.ui_epoch    = ui + 1;
    s_vlp_model.state_epoch = st + 1;
    s_vlp_have_ui = true;
    pthread_mutex_unlock(&s_vlp_lock);
}

static void vlp_parse_state(const uint8_t *data, unsigned int len, int32_t ind)
{
    if (ind + 1 > (int)len) return;
    uint8_t count = data[ind++];

    pthread_mutex_lock(&s_vlp_lock);
    bool changed = false;
    for (uint8_t i = 0; i < count; i++) {
        if (ind + 5 > (int)len) break;
        uint8_t id = data[ind++];
        float v = buffer_get_float32(data, VLP_SCALE, &ind);
        for (uint8_t k = 0; k < s_vlp_model.count; k++) {
            if (s_vlp_model.ctrl[k].id == id) {
                s_vlp_model.ctrl[k].value = v;
                changed = true;
                break;
            }
        }
    }
    if (changed) s_vlp_model.state_epoch++;
    pthread_mutex_unlock(&s_vlp_lock);
}

static void vlp_parse_dash(const uint8_t *data, unsigned int len, int32_t ind)
{
    if (ind + 16 > (int)len) return;
    int32_t ca  = buffer_get_int32(data, &ind);
    float   cr  = buffer_get_float32(data, VLP_SCALE, &ind);
    int32_t cp  = buffer_get_int32(data, &ind);
    float   rpm = buffer_get_float32(data, VLP_SCALE, &ind);

    pthread_mutex_lock(&s_vlp_lock);
    s_vlp_dash.valid           = true;
    s_vlp_dash.cruise_active   = (ca != 0);
    s_vlp_dash.cruise_rpm      = cr;
    s_vlp_dash.current_profile = cp / 1000;
    s_vlp_dash.rpm_per_ms      = rpm;
    s_vlp_dash_rx_ms           = rpi_tick_ms();
    pthread_mutex_unlock(&s_vlp_lock);
}

void vesc_lisp_panel_process_response(const uint8_t *data, unsigned int len)
{
    if (!data || len < 4) return;
    if (data[0] != COMM_CUSTOM_APP_DATA) return;
    if (data[1] != VLP_MAGIC0 || data[2] != VLP_MAGIC1) return;

    uint8_t msg = data[3];
    int32_t ind = 4;
    if (msg == VLP_MSG_UI_DESC) {
        vlp_parse_ui_desc(data, len, ind);
    } else if (msg == VLP_MSG_STATE) {
        vlp_parse_state(data, len, ind);
    } else if (msg == VLP_MSG_DASH) {
        vlp_parse_dash(data, len, ind);
    }
}

bool vesc_lisp_panel_get_model(vlp_model_t *out)
{
    if (!out) return false;
    pthread_mutex_lock(&s_vlp_lock);
    bool ok = s_vlp_have_ui;
    if (ok) *out = s_vlp_model;
    else memset(out, 0, sizeof(*out));
    pthread_mutex_unlock(&s_vlp_lock);
    return ok;
}

void vesc_lisp_panel_send_action(uint8_t ctrl_id, float value)
{
    pthread_mutex_lock(&s_vlp_lock);
    int next = (s_vlp_q_head + 1) % RPI_VLP_Q_CAP;
    if (next != s_vlp_q_tail) {
        s_vlp_q[s_vlp_q_head].id    = ctrl_id;
        s_vlp_q[s_vlp_q_head].value = value;
        s_vlp_q_head = next;
    }
    pthread_mutex_unlock(&s_vlp_lock);
}

void vesc_lisp_panel_init(uint8_t id)
{
    (void)id;
    pthread_mutex_lock(&s_vlp_lock);
    memset(&s_vlp_model, 0, sizeof(s_vlp_model));
    memset(&s_vlp_dash, 0, sizeof(s_vlp_dash));
    s_vlp_have_ui = false;
    s_vlp_dash_rx_ms = 0;
    s_vlp_q_head = s_vlp_q_tail = 0;
    pthread_mutex_unlock(&s_vlp_lock);
}

void vesc_lisp_panel_set_target(uint8_t id) { s_vlp_target = id; }
void vesc_lisp_panel_set_enabled(bool en) { s_vlp_enabled = en; }
void vesc_lisp_panel_polls_pause(bool p) { s_vlp_paused = p; }
void vesc_lisp_panel_request_ui(void) { vlp_send_req(VLP_MSG_REQ_UI, 0, 0.0f, false); }
void vesc_lisp_panel_request_state(void) { vlp_send_req(VLP_MSG_REQ_STATE, 0, 0.0f, false); }
void vesc_lisp_panel_request_dash(void) { vlp_send_req(VLP_MSG_REQ_DASH, 0, 0.0f, false); }

void vesc_lisp_panel_poll_loop(void)
{
    if (!s_vlp_enabled || s_vlp_paused) return;

    for (;;) {
        rpi_vlp_action_t a;
        bool has = false;
        pthread_mutex_lock(&s_vlp_lock);
        if (s_vlp_q_tail != s_vlp_q_head) {
            a = s_vlp_q[s_vlp_q_tail];
            s_vlp_q_tail = (s_vlp_q_tail + 1) % RPI_VLP_Q_CAP;
            has = true;
        }
        pthread_mutex_unlock(&s_vlp_lock);
        if (!has) break;
        vlp_send_req(VLP_MSG_ACTION, a.id, a.value, true);
    }

    pthread_mutex_lock(&s_vlp_lock);
    bool have_ui = s_vlp_have_ui;
    pthread_mutex_unlock(&s_vlp_lock);

    if (!have_ui) vesc_lisp_panel_request_ui();
    else          vesc_lisp_panel_request_state();
}

void vesc_lisp_panel_dash_loop(void)
{
    if (s_vlp_paused) return;
    vesc_lisp_panel_request_dash();
}

void vesc_lisp_panel_set_pas(float a)
{
    uint8_t buf[12];
    int32_t ind = 0;
    buf[ind++] = COMM_CUSTOM_APP_DATA;
    buf[ind++] = VLP_MAGIC0;
    buf[ind++] = VLP_MAGIC1;
    buf[ind++] = VLP_MSG_PAS_SET;
    buf[ind++] = settings_wrapper_get_controller_id();
    buffer_append_float32(buf, a, VLP_SCALE, &ind);
    rpi_vesc_send_payload_to(vlp_target_id(), buf, (size_t)ind, true);
}

bool vesc_lisp_panel_get_dash(vlp_dash_t *out)
{
    if (!out) return false;
    pthread_mutex_lock(&s_vlp_lock);
    bool ok = s_vlp_dash.valid && ((rpi_tick_ms() - s_vlp_dash_rx_ms) < 3000U);
    if (ok) *out = s_vlp_dash;
    else memset(out, 0, sizeof(*out));
    pthread_mutex_unlock(&s_vlp_lock);
    return ok;
}

/* --------------------------------------------------------- LISP code store (real CAN/USB) */

#define LISP_CHUNK_SZ     256
#define LISP_MAX_SZ       (120 * 1024)
#define LISP_BLOB_HDR     6
#define LISP_STEP_TO_MS   2000
#define LISP_ERASE_TO_MS  8000
#define LISP_RETRIES      5

enum { VLC_OP_NONE = 0, VLC_OP_UPLOAD, VLC_OP_READ };

static pthread_mutex_t s_vlc_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_vlc_cond = PTHREAD_COND_INITIALIZER;
static uint8_t         s_vlc_target = 0;
static volatile bool   s_vlc_busy = false;
static int             s_vlc_op = VLC_OP_NONE;

static bool            s_vlc_ack_ready = false;
static uint8_t         s_vlc_ack_cmd = 0;
static bool            s_vlc_ack_ok = false;
static uint32_t        s_vlc_ack_off = 0;
static uint32_t        s_vlc_ack_len = 0;
static uint32_t        s_vlc_read_total = 0;

static uint8_t        *s_vlc_buf = NULL;
static uint32_t        s_vlc_buf_cap = 0;
static uint32_t        s_vlc_total = 0;
static bool            s_vlc_run_after = false;
static vlc_progress_cb_t    s_vlc_progress = NULL;
static vlc_upload_done_cb_t s_vlc_up_done = NULL;
static vlc_read_done_cb_t   s_vlc_rd_done = NULL;
static void           *s_vlc_user = NULL;

typedef struct {
    vlc_progress_cb_t    progress;
    vlc_read_done_cb_t   rd_done;
    vlc_upload_done_cb_t up_done;
    void                *user;
    vlc_result_t         res;
    uint32_t             done_b;
    uint32_t             total_b;
    char                *code;
    uint32_t             code_len;
    bool                 is_progress;
} vlc_ui_msg_t;

static void vlc_dispatch_lvgl(void *arg)
{
    vlc_ui_msg_t *m = (vlc_ui_msg_t *)arg;
    if (!m) return;
    if (m->is_progress) {
        if (m->progress) m->progress(m->user, m->done_b, m->total_b);
    } else if (m->rd_done) {
        m->rd_done(m->user, m->res, (m->res == VLC_OK) ? m->code : NULL, m->code_len);
        free(m->code);
    } else if (m->up_done) {
        m->up_done(m->user, m->res);
    }
    free(m);
}

static void vlc_post_progress(uint32_t done_b, uint32_t total_b)
{
    if (!s_vlc_progress) return;
    vlc_ui_msg_t *m = calloc(1, sizeof *m);
    if (!m) return;
    m->is_progress = true;
    m->progress    = s_vlc_progress;
    m->user        = s_vlc_user;
    m->done_b      = done_b;
    m->total_b     = total_b;
    lv_async_call(vlc_dispatch_lvgl, m);
}

static inline uint8_t vlc_target_id(void)
{
    return s_vlc_target ? s_vlc_target : settings_wrapper_get_target_vesc_id();
}

static void vlc_send_set_running(bool run)
{
    uint8_t b[2] = { COMM_LISP_SET_RUNNING, run ? 1 : 0 };
    rpi_vesc_send_payload_to(vlc_target_id(), b, 2, false);
}

static bool vlc_wait_ack(uint8_t cmd, uint32_t timeout_ms)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec  += timeout_ms / 1000U;
    ts.tv_nsec += (long)(timeout_ms % 1000U) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&s_vlc_lock);
    while (!s_vlc_ack_ready) {
        if (pthread_cond_timedwait(&s_vlc_cond, &s_vlc_lock, &ts) == ETIMEDOUT) {
            pthread_mutex_unlock(&s_vlc_lock);
            return false;
        }
    }
    s_vlc_ack_ready = false;
    bool match = (s_vlc_ack_cmd == cmd);
    pthread_mutex_unlock(&s_vlc_lock);
    return match;
}

static void vlc_clear_ack(void)
{
    pthread_mutex_lock(&s_vlc_lock);
    s_vlc_ack_ready = false;
    pthread_mutex_unlock(&s_vlc_lock);
}

static bool vlc_step_erase(uint32_t size)
{
    for (int retry = 0; retry < LISP_RETRIES; retry++) {
        uint8_t b[5];
        int32_t ind = 0;
        b[ind++] = COMM_LISP_ERASE_CODE;
        buffer_append_int32(b, (int32_t)size, &ind);
        vlc_clear_ack();
        rpi_vesc_send_payload_to(vlc_target_id(), b, (size_t)ind, false);
        if (vlc_wait_ack(COMM_LISP_ERASE_CODE, LISP_ERASE_TO_MS) && s_vlc_ack_ok) {
            return true;
        }
    }
    return false;
}

static bool vlc_step_write(uint32_t offset, const uint8_t *data, uint32_t n)
{
    for (int retry = 0; retry < LISP_RETRIES; retry++) {
        uint8_t b[5 + LISP_CHUNK_SZ];
        int32_t ind = 0;
        b[ind++] = COMM_LISP_WRITE_CODE;
        buffer_append_uint32(b, offset, &ind);
        memcpy(b + ind, data, n);
        ind += (int32_t)n;
        vlc_clear_ack();
        rpi_vesc_send_payload_to(vlc_target_id(), b, (size_t)ind, false);
        if (vlc_wait_ack(COMM_LISP_WRITE_CODE, LISP_STEP_TO_MS) && s_vlc_ack_ok && s_vlc_ack_off == offset) {
            return true;
        }
    }
    return false;
}

static bool vlc_step_read(uint32_t offset, uint32_t n)
{
    bool ble = settings_wrapper_get_vesc_link_ble();
    int retries = ble ? 12 : LISP_RETRIES;
    uint32_t to_ms = ble ? 500U : LISP_STEP_TO_MS;
    for (int retry = 0; retry < retries; retry++) {
        uint8_t b[9];
        int32_t ind = 0;
        b[ind++] = COMM_LISP_READ_CODE;
        buffer_append_int32(b, (int32_t)n, &ind);
        buffer_append_int32(b, (int32_t)offset, &ind);
        vlc_clear_ack();
        rpi_vesc_send_payload_to(vlc_target_id(), b, (size_t)ind, false);
        if (vlc_wait_ack(COMM_LISP_READ_CODE, to_ms) && s_vlc_ack_off == offset) {
            return true;
        }
        fprintf(stderr, "vlc: read retry %d/%d off=%u (got_off=%u len=%u)\n",
                retry + 1, retries, (unsigned)offset,
                (unsigned)s_vlc_ack_off, (unsigned)s_vlc_ack_len);
    }
    return false;
}

static void *vlc_worker_thread(void *arg)
{
    (void)arg;
    vesc_lisp_panel_polls_pause(true);
    /* Wait 120ms so any in-flight telemetry reply finishes before LISP uses s_can_rx_reasm[] */
    usleep(120000);

    if (s_vlc_op == VLC_OP_UPLOAD) {
        vlc_result_t res = VLC_OK;
        vlc_clear_ack();
        vlc_send_set_running(false);
        vlc_wait_ack(COMM_LISP_SET_RUNNING, 500);

        if (!vlc_step_erase(s_vlc_total + 100U)) {
            res = VLC_ERR_TIMEOUT;
        } else {
            for (uint32_t off = 0; off < s_vlc_total; ) {
                uint32_t n = s_vlc_total - off;
                if (n > LISP_CHUNK_SZ) n = LISP_CHUNK_SZ;
                if (!vlc_step_write(off, s_vlc_buf + off, n)) {
                    res = VLC_ERR_TIMEOUT;
                    break;
                }
                off += n;
                vlc_post_progress(off, s_vlc_total);
            }
            if (res == VLC_OK && s_vlc_run_after) {
                vlc_clear_ack();
                vlc_send_set_running(true);
                vlc_wait_ack(COMM_LISP_SET_RUNNING, 500);
            }
        }

        free(s_vlc_buf);
        s_vlc_buf = NULL;
        vlc_upload_done_cb_t cb = s_vlc_up_done;
        void *user = s_vlc_user;
        s_vlc_op = VLC_OP_NONE;
        s_vlc_busy = false;
        vesc_lisp_panel_polls_pause(false);

        if (cb) {
            vlc_ui_msg_t *m = calloc(1, sizeof *m);
            if (m) {
                m->up_done = cb;
                m->user    = user;
                m->res     = res;
                lv_async_call(vlc_dispatch_lvgl, m);
            }
        }
    } else if (s_vlc_op == VLC_OP_READ) {
        vlc_result_t res = VLC_OK;
        uint32_t code_len = 0;
        s_vlc_read_total = 0;
        if (!vlc_step_read(0, LISP_CHUNK_SZ)) {
            res = VLC_ERR_TIMEOUT;
        } else if (s_vlc_read_total == 0) {
            res = VLC_ERR_EMPTY;
        } else {
            uint32_t total = s_vlc_read_total;
            if (total > s_vlc_buf_cap - 1U) total = s_vlc_buf_cap - 1U;
            uint32_t have = s_vlc_ack_len;
            vlc_post_progress(have, total);
            while (have < total) {
                uint32_t n = total - have;
                if (n > LISP_CHUNK_SZ) n = LISP_CHUNK_SZ;
                if (!vlc_step_read(have, n)) {
                    res = VLC_ERR_TIMEOUT;
                    break;
                }
                if (s_vlc_ack_len == 0) break;
                have += s_vlc_ack_len;
                vlc_post_progress(have, total);
            }
            if (res == VLC_OK) {
                s_vlc_buf[have] = '\0';
                code_len = (uint32_t)strnlen((const char *)s_vlc_buf, have);
            }
            fprintf(stderr, "vlc: read finished res=%d have=%u/%u code_len=%u\n",
                    (int)res, (unsigned)have, (unsigned)total, (unsigned)code_len);
        }

        char *code_copy = NULL;
        if (res == VLC_OK && s_vlc_buf) {
            code_copy = malloc(code_len + 1U);
            if (code_copy) {
                memcpy(code_copy, s_vlc_buf, code_len);
                code_copy[code_len] = '\0';
            } else {
                res = VLC_ERR_TIMEOUT;
            }
        }
        free(s_vlc_buf);
        s_vlc_buf = NULL;
        vlc_read_done_cb_t cb = s_vlc_rd_done;
        void *user = s_vlc_user;
        s_vlc_op = VLC_OP_NONE;
        s_vlc_busy = false;
        vesc_lisp_panel_polls_pause(false);

        if (cb) {
            vlc_ui_msg_t *m = calloc(1, sizeof *m);
            if (m) {
                m->rd_done  = cb;
                m->user     = user;
                m->res      = res;
                m->code     = code_copy;
                m->code_len = code_len;
                lv_async_call(vlc_dispatch_lvgl, m);
            } else {
                free(code_copy);
            }
        } else {
            free(code_copy);
        }
    }
    return NULL;
}

void vesc_lisp_code_process_response(const uint8_t *data, unsigned int len)
{
    if (!s_vlc_busy || !data || len < 1) return;
    uint8_t cmd = data[0];
    int32_t ind = 1;

    pthread_mutex_lock(&s_vlc_lock);
    switch (cmd) {
    case COMM_LISP_ERASE_CODE:
    case COMM_LISP_SET_RUNNING:
        s_vlc_ack_ok    = (ind < (int)len) ? (data[ind] != 0) : true;
        s_vlc_ack_cmd   = cmd;
        s_vlc_ack_off   = 0;
        s_vlc_ack_len   = 0;
        s_vlc_ack_ready = true;
        pthread_cond_signal(&s_vlc_cond);
        break;
    case COMM_LISP_WRITE_CODE:
        s_vlc_ack_ok = (ind < (int)len) ? (data[ind++] != 0) : false;
        if (ind + 4 <= (int)len) s_vlc_ack_off = buffer_get_uint32(data, &ind);
        s_vlc_ack_cmd   = cmd;
        s_vlc_ack_len   = 0;
        s_vlc_ack_ready = true;
        pthread_cond_signal(&s_vlc_cond);
        break;
    case COMM_LISP_READ_CODE:
        if (ind + 8 <= (int)len) {
            uint32_t total = buffer_get_uint32(data, &ind);
            uint32_t off   = buffer_get_uint32(data, &ind);
            uint32_t dn    = (uint32_t)len - (uint32_t)ind;
            if (s_vlc_buf && off + dn <= s_vlc_buf_cap) {
                memcpy(s_vlc_buf + off, data + ind, dn);
            } else {
                dn = 0;
            }
            s_vlc_read_total = total;
            s_vlc_ack_cmd    = cmd;
            s_vlc_ack_off    = off;
            s_vlc_ack_len    = dn;
            s_vlc_ack_ready  = true;
            pthread_cond_signal(&s_vlc_cond);
        }
        break;
    default:
        break;
    }
    pthread_mutex_unlock(&s_vlc_lock);
}

void vesc_lisp_code_init(uint8_t id) { s_vlc_target = id; }
void vesc_lisp_code_set_target(uint8_t id) { s_vlc_target = id; }
bool vesc_lisp_code_busy(void) { return s_vlc_busy; }

void vesc_lisp_code_set_running(bool run)
{
    if (s_vlc_busy) return;
    vlc_send_set_running(run);
}

bool vesc_lisp_code_repl(const char *e, uint32_t l)
{
    if (!e || !l || s_vlc_busy || l > VESC_LISP_REPL_MAX) return false;
    uint8_t b[1 + VESC_LISP_REPL_MAX + 1];
    b[0] = COMM_LISP_REPL_CMD;
    memcpy(b + 1, e, l);
    b[1 + l] = '\0';
    rpi_vesc_send_payload_to(vlc_target_id(), b, l + 2U, false);
    return true;
}

bool vesc_lisp_code_read(vlc_progress_cb_t progress, vlc_read_done_cb_t done, void *user)
{
    if (s_vlc_busy) return false;
    uint8_t *buf = calloc(1, LISP_MAX_SZ);
    if (!buf) return false;

    s_vlc_buf      = buf;
    s_vlc_buf_cap  = LISP_MAX_SZ;
    s_vlc_total    = 0;
    s_vlc_progress = progress;
    s_vlc_up_done  = NULL;
    s_vlc_rd_done  = done;
    s_vlc_user     = user;
    s_vlc_op       = VLC_OP_READ;
    s_vlc_busy     = true;

    pthread_t tid;
    if (pthread_create(&tid, NULL, vlc_worker_thread, NULL) != 0) {
        free(s_vlc_buf);
        s_vlc_buf = NULL;
        s_vlc_busy = false;
        return false;
    }
    pthread_detach(tid);
    return true;
}

bool vesc_lisp_code_upload(const char *code, uint32_t len, bool run_after,
                           vlc_progress_cb_t progress, vlc_upload_done_cb_t done,
                           void *user)
{
    if (!code || s_vlc_busy) return false;
    uint32_t packed_len = 2U + len + 1U + 2U;
    uint32_t blob_len   = LISP_BLOB_HDR + packed_len;
    if (blob_len > LISP_MAX_SZ) return false;

    uint8_t *buf = malloc(blob_len);
    if (!buf) return false;

    uint8_t *packed = buf + LISP_BLOB_HDR;
    packed[0] = 0;
    packed[1] = 0;
    memcpy(packed + 2, code, len);
    packed[2 + len] = '\0';
    packed[3 + len] = 0;
    packed[4 + len] = 0;

    int32_t ind = 0;
    buffer_append_uint32(buf, packed_len - 2U, &ind);
    buffer_append_uint16(buf, crc16(packed, packed_len), &ind);

    s_vlc_buf       = buf;
    s_vlc_buf_cap   = blob_len;
    s_vlc_total     = blob_len;
    s_vlc_run_after = run_after;
    s_vlc_progress  = progress;
    s_vlc_up_done   = done;
    s_vlc_rd_done   = NULL;
    s_vlc_user      = user;
    s_vlc_op        = VLC_OP_UPLOAD;
    s_vlc_busy      = true;

    pthread_t tid;
    if (pthread_create(&tid, NULL, vlc_worker_thread, NULL) != 0) {
        free(s_vlc_buf);
        s_vlc_buf = NULL;
        s_vlc_busy = false;
        return false;
    }
    pthread_detach(tid);
    return true;
}

/* ------------------------------------------------- real CAN/USB config transport (vct_*) */

#include "vesc_can/vesc_datatypes.h"
#include "vesc_config_priv.h"

#define VCT_TIMEOUT_MS 2000U
#define VCT_MAX_TX     600

typedef enum { REQ_NONE = 0, REQ_GET, REQ_SET, REQ_FW, REQ_DETECT, REQ_RAW } vct_req_kind_t;

static pthread_mutex_t    s_vct_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile bool      s_vct_in_flight = false;
static vct_req_kind_t     s_vct_req = REQ_NONE;
static uint8_t            s_vct_expected_cmd = 0;
static const vc_table_t  *s_vct_table = NULL;
static vc_value_t        *s_vct_vals_out = NULL;
static vct_cb_t           s_vct_cb = NULL;
static vct_fw_cb_t        s_vct_fw_cb = NULL;
static vct_detect_cb_t    s_vct_det_cb = NULL;
static vct_raw_cb_t       s_vct_raw_cb = NULL;
static void              *s_vct_user = NULL;
static uint32_t           s_vct_deadline_ms = 0;
static uint8_t            s_vct_retries_left = 0;
static uint8_t            s_vct_target_override = 0;
static uint8_t            s_vct_txbuf[VCT_MAX_TX];
static lv_timer_t        *s_vct_timer = NULL;

typedef struct {
    vct_req_kind_t   req;
    vct_cb_t         cb;
    vct_fw_cb_t      fw_cb;
    vct_detect_cb_t  det_cb;
    vct_raw_cb_t     raw_cb;
    void            *user;
    vc_result_t      res;
    uint8_t          fw_major, fw_minor;
    int              det_res;
    uint8_t          raw_ok;
    uint8_t          raw_data[128];
    unsigned int     raw_len;
} vct_done_msg_t;

static void vct_dispatch_lvgl(void *arg)
{
    vct_done_msg_t *m = (vct_done_msg_t *)arg;
    if (!m) return;
    if (m->req == REQ_FW) {
        if (m->fw_cb) m->fw_cb(m->fw_major, m->fw_minor, m->res == VC_OK, m->user);
    } else if (m->req == REQ_DETECT) {
        if (m->det_cb) m->det_cb(m->det_res, m->user);
    } else if (m->req == REQ_RAW) {
        if (m->raw_cb) m->raw_cb(m->raw_ok, m->raw_len ? m->raw_data : NULL, m->raw_len, m->user);
    } else {
        if (m->cb) m->cb(m->res, m->user);
    }
    free(m);
}

static inline uint8_t vct_target(void)
{
    return s_vct_target_override ? s_vct_target_override : settings_wrapper_get_target_vesc_id();
}

static void vct_timeout_timer_cb(lv_timer_t *t)
{
    (void)t;
    vct_done_msg_t *m = NULL;
    bool retry_get = false;
    uint8_t retry_cmd = 0;
    pthread_mutex_lock(&s_vct_lock);
    if (s_vct_in_flight && (int32_t)(rpi_tick_ms() - s_vct_deadline_ms) >= 0) {
        if (s_vct_req == REQ_GET && s_vct_retries_left > 0) {
            s_vct_retries_left--;
            s_vct_deadline_ms = rpi_tick_ms() + 450U;
            retry_get = true;
            retry_cmd = s_vct_expected_cmd;
        } else {
            s_vct_in_flight = false;
            fprintf(stderr, "vct: timeout req=%d cmd=%u\n", (int)s_vct_req, (unsigned)s_vct_expected_cmd);
            m = calloc(1, sizeof *m);
            if (m) {
                m->req    = s_vct_req;
                m->cb     = s_vct_cb;
                m->fw_cb  = s_vct_fw_cb;
                m->det_cb = s_vct_det_cb;
                m->raw_cb = s_vct_raw_cb;
                m->user   = s_vct_user;
                m->res    = VC_ERR_TIMEOUT;
                m->det_res = VCT_DETECT_TIMEOUT;
                m->raw_ok  = 0;
            }
        }
    }
    pthread_mutex_unlock(&s_vct_lock);
    if (retry_get) {
        fprintf(stderr, "vct: retry cmd=%u over BLE\n", (unsigned)retry_cmd);
        rpi_vesc_send_payload_to(vct_target(), &retry_cmd, 1, false);
    }
    if (m) vct_dispatch_lvgl(m);
}

void vct_init(void)
{
    if (!s_vct_timer) {
        s_vct_timer = lv_timer_create(vct_timeout_timer_cb, 100, NULL);
    }
}

bool vct_busy(void) { return s_vct_in_flight; }
void vesc_config_set_target(uint8_t controller_id) { s_vct_target_override = controller_id; }

static bool vct_begin(vct_req_kind_t req, uint8_t expected_cmd, const vc_table_t *t,
                      vc_value_t *vals_out, vct_cb_t cb, vct_fw_cb_t fw_cb,
                      vct_detect_cb_t det_cb, vct_raw_cb_t raw_cb,
                      void *user, uint32_t timeout_ms)
{
    vct_init();
    pthread_mutex_lock(&s_vct_lock);
    if (s_vct_in_flight) {
        pthread_mutex_unlock(&s_vct_lock);
        return false;
    }
    s_vct_in_flight    = true;
    s_vct_req          = req;
    s_vct_expected_cmd = expected_cmd;
    s_vct_table        = t;
    s_vct_vals_out     = vals_out;
    s_vct_cb           = cb;
    s_vct_fw_cb        = fw_cb;
    s_vct_det_cb       = det_cb;
    s_vct_raw_cb       = raw_cb;
    s_vct_user         = user;
    bool ble_get = (req == REQ_GET && settings_wrapper_get_vesc_link_ble());
    s_vct_deadline_ms  = rpi_tick_ms() + (ble_get ? 550U : timeout_ms);
    s_vct_retries_left = ble_get ? 18 : 0;
    pthread_mutex_unlock(&s_vct_lock);
    return true;
}

bool vesc_config_transport_process_response(const uint8_t *data, unsigned int len)
{
    if (!data || len < 1) return false;
    uint8_t cmd = data[0];

    pthread_mutex_lock(&s_vct_lock);
    if (!s_vct_in_flight || cmd != s_vct_expected_cmd) {
        pthread_mutex_unlock(&s_vct_lock);
        return false;
    }
    s_vct_in_flight = false;
    vct_req_kind_t    req      = s_vct_req;
    const vc_table_t *table    = s_vct_table;
    vc_value_t       *vals_out = s_vct_vals_out;
    vct_done_msg_t *m = calloc(1, sizeof *m);
    if (m) {
        m->req    = req;
        m->cb     = s_vct_cb;
        m->fw_cb  = s_vct_fw_cb;
        m->det_cb = s_vct_det_cb;
        m->raw_cb = s_vct_raw_cb;
        m->user   = s_vct_user;
        m->res    = VC_OK;
    }
    pthread_mutex_unlock(&s_vct_lock);

    if (!m) return true;

    if (req == REQ_FW) {
        if (len >= 3) {
            m->fw_major = data[1];
            m->fw_minor = data[2];
        } else {
            m->res = VC_ERR_INTERNAL;
        }
    } else if (req == REQ_GET) {
        if (!table || !vals_out || !vesc_config_deserialize(table, data + 1, len - 1, vals_out)) {
            fprintf(stderr, "vct: deserialize failed cmd=%u len=%u\n", (unsigned)cmd, len);
            m->res = VC_ERR_SIGNATURE;
        }
    } else if (req == REQ_DETECT) {
        int32_t ind = 1;
        m->det_res = (len >= 3) ? (int)buffer_get_int16(data, &ind) : VCT_DETECT_TIMEOUT;
    } else if (req == REQ_RAW) {
        m->raw_ok  = 1;
        m->raw_len = (len > 1) ? (len - 1) : 0;
        if (m->raw_len > sizeof(m->raw_data)) m->raw_len = sizeof(m->raw_data);
        if (m->raw_len > 0) memcpy(m->raw_data, data + 1, m->raw_len);
    }

    lv_async_call(vct_dispatch_lvgl, m);
    return true;
}

vc_result_t vct_get(const vc_table_t *t, bool defaults, vc_value_t *vals_out,
                    vct_cb_t cb, void *user)
{
    uint8_t cmd = (t->kind == 0)
        ? (defaults ? COMM_GET_MCCONF_DEFAULT : COMM_GET_MCCONF)
        : (defaults ? COMM_GET_APPCONF_DEFAULT : COMM_GET_APPCONF);
    if (!vct_begin(REQ_GET, cmd, t, vals_out, cb, NULL, NULL, NULL, user, VCT_TIMEOUT_MS)) {
        return VC_ERR_BUSY;
    }
    rpi_vesc_send_payload_to(vct_target(), &cmd, 1, false);
    return VC_OK;
}

vc_result_t vct_set(const vc_table_t *t, const vc_value_t *vals,
                    vct_cb_t cb, void *user)
{
    uint8_t cmd = (t->kind == 0) ? COMM_SET_MCCONF : COMM_SET_APPCONF;
    s_vct_txbuf[0] = cmd;
    size_t n = vesc_config_serialize(t, vals, s_vct_txbuf + 1, sizeof(s_vct_txbuf) - 1);
    if (n == 0) return VC_ERR_INTERNAL;
    uint32_t to_ms = settings_wrapper_get_vesc_link_ble() ? 4000U : VCT_TIMEOUT_MS;
    if (!vct_begin(REQ_SET, cmd, t, NULL, cb, NULL, NULL, NULL, user, to_ms)) {
        return VC_ERR_BUSY;
    }
    rpi_vesc_send_payload_to(vct_target(), s_vct_txbuf, n + 1, false);
    return VC_OK;
}

vc_result_t vct_probe_fw(vct_fw_cb_t cb, void *user)
{
    if (!vct_begin(REQ_FW, COMM_FW_VERSION, NULL, NULL, NULL, cb, NULL, NULL, user, VCT_TIMEOUT_MS)) {
        return VC_ERR_BUSY;
    }
    uint8_t cmd = COMM_FW_VERSION;
    rpi_vesc_send_payload_to(vct_target(), &cmd, 1, false);
    return VC_OK;
}

vc_result_t vct_detect_foc(bool detect_can, double max_power_loss, double min_current_in,
                           double max_current_in, double openloop_rpm, double sl_erpm,
                           vct_detect_cb_t cb, void *user)
{
    int32_t ind = 0;
    s_vct_txbuf[ind++] = COMM_DETECT_APPLY_ALL_FOC;
    s_vct_txbuf[ind++] = detect_can ? 1 : 0;
    buffer_append_int32(s_vct_txbuf, (int32_t)llround(max_power_loss * 1e3), &ind);
    buffer_append_int32(s_vct_txbuf, (int32_t)llround(min_current_in  * 1e3), &ind);
    buffer_append_int32(s_vct_txbuf, (int32_t)llround(max_current_in  * 1e3), &ind);
    buffer_append_int32(s_vct_txbuf, (int32_t)llround(openloop_rpm    * 1e3), &ind);
    buffer_append_int32(s_vct_txbuf, (int32_t)llround(sl_erpm         * 1e3), &ind);
    if (!vct_begin(REQ_DETECT, COMM_DETECT_APPLY_ALL_FOC, NULL, NULL, NULL, NULL,
                   cb, NULL, user, 120000U)) {
        return VC_ERR_BUSY;
    }
    rpi_vesc_send_payload_to(vct_target(), s_vct_txbuf, (size_t)ind, false);
    return VC_OK;
}

vc_result_t vct_request_raw(uint8_t cmd, const uint8_t *body, unsigned int body_len,
                            unsigned int timeout_ms, vct_raw_cb_t cb, void *user)
{
    if (1U + body_len > sizeof(s_vct_txbuf)) return VC_ERR_INTERNAL;
    s_vct_txbuf[0] = cmd;
    if (body_len && body) memcpy(s_vct_txbuf + 1, body, body_len);
    if (!vct_begin(REQ_RAW, cmd, NULL, NULL, NULL, NULL, NULL, cb, user, timeout_ms)) {
        return VC_ERR_BUSY;
    }
    rpi_vesc_send_payload_to(vct_target(), s_vct_txbuf, 1U + body_len, false);
    return VC_OK;
}

/* ------------------------------------------------- thread-safe lv_async_call (-Wl,--wrap=lv_async_call) */

#define RPI_ASYNC_Q_CAP 128
typedef struct {
    lv_async_cb_t cb;
    void         *arg;
} rpi_async_item_t;

static pthread_mutex_t  s_async_lock = PTHREAD_MUTEX_INITIALIZER;
static rpi_async_item_t s_async_q[RPI_ASYNC_Q_CAP];
static int              s_async_head = 0, s_async_tail = 0;

lv_res_t __wrap_lv_async_call(lv_async_cb_t async_xcb, void *user_data)
{
    if (!async_xcb) return LV_RES_INV;
    pthread_mutex_lock(&s_async_lock);
    int next = (s_async_head + 1) % RPI_ASYNC_Q_CAP;
    if (next == s_async_tail) {
        pthread_mutex_unlock(&s_async_lock);
        return LV_RES_INV;
    }
    s_async_q[s_async_head].cb  = async_xcb;
    s_async_q[s_async_head].arg = user_data;
    s_async_head = next;
    pthread_mutex_unlock(&s_async_lock);
    return LV_RES_OK;
}

void rpi_lvgl_async_drain(void)
{
    pthread_mutex_lock(&s_async_lock);
    int avail = (s_async_head - s_async_tail + RPI_ASYNC_Q_CAP) % RPI_ASYNC_Q_CAP;
    pthread_mutex_unlock(&s_async_lock);
    for (int i = 0; i < avail; i++) {
        rpi_async_item_t it;
        pthread_mutex_lock(&s_async_lock);
        if (s_async_tail == s_async_head) {
            pthread_mutex_unlock(&s_async_lock);
            break;
        }
        it = s_async_q[s_async_tail];
        s_async_tail = (s_async_tail + 1) % RPI_ASYNC_Q_CAP;
        pthread_mutex_unlock(&s_async_lock);
        it.cb(it.arg);
    }
}

/* --------------------------------------------------------- BSP / files (fake) */

esp_err_t bsp_sdcard_mount(void) { return ESP_OK; }
esp_err_t bsp_display_lock(uint32_t timeout_ms) { (void)timeout_ms; return ESP_OK; }
void bsp_display_unlock(void) { }

size_t strlcpy(char *dst, const char *src, size_t sz)
{
    size_t len = strlen(src);
    if (sz) {
        size_t n = len >= sz ? sz - 1 : len;
        memcpy(dst, src, n);
        dst[n] = '\0';
    }
    return len;
}

size_t strlcat(char *dst, const char *src, size_t sz)
{
    size_t dlen = strnlen(dst, sz);
    if (dlen == sz) return sz + strlen(src);
    return dlen + strlcpy(dst + dlen, src, sz - dlen);
}

void files_screen_show(void);

/* VESC BLE link (ble_vesc_* / vesc_ble_link_*) lives in rpi_ble_central.c */
/* Real SocketCAN bus scanner, stats & frame log live in rpi_vesc.c */
