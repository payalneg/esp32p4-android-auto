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
#include <unistd.h>

static pas_settings_t s_pas = {
    .enabled = false, .reverse = false, .level = 1, .level_count = 5,
    .max_current_a = 42.0f, .mode = 1 /* PROPORTIONAL */,
    .start_delay_ms = 250, .start_current_pct = 40, .ramp_up_aps = 25.0f,
    .stop_delay_ms = 400, .min_cadence_rpm = 20, .full_cadence_rpm = 75,
};
static bool s_pas_bound = false, s_pas_scanning = false;
static bool s_spd_ble = false, s_spd_bound = false, s_spd_scanning = false;
static float s_trip_km = 0.0f, s_odo_km = 0.0f;

void pas_init(void) { }
void pas_get_settings(pas_settings_t *out) { if (out) *out = s_pas; }
void pas_set_settings(const pas_settings_t *s) { if (s) s_pas = *s; }
void pas_set_enabled(bool en) { s_pas.enabled = en; }
void pas_set_level(uint8_t lvl) { s_pas.level = lvl; }
void pas_sensor_select(const uint8_t addr[6], uint8_t t) { (void)addr; (void)t; }
void pas_sensor_forget(void) { s_pas_bound = false; }

void pas_get_telem(pas_telem_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->sensor_bound     = s_pas_bound;
    out->sensor_connected = false;
    out->scanning         = s_pas_scanning;
    out->battery          = -1;
}

void speed_sensor_init(void) { }
bool speed_source_is_ble(void) { return s_spd_ble; }
void speed_sensor_set_source(bool ble) { s_spd_ble = ble; }
float speed_sensor_get_kmh(void) { return 0.0f; }
bool speed_sensor_is_fresh(void) { return false; }
float speed_sensor_get_trip_km(void) { return s_trip_km; }
float speed_sensor_get_odometer_km(void) { return s_odo_km; }
void speed_sensor_trip_reset(void) { s_trip_km = 0.0f; }
void speed_sensor_set_odometer_km(float km) { if (km >= 0.0f) s_odo_km = km; }
void speed_sensor_select(const uint8_t a[6], uint8_t t) { (void)a; (void)t; }
void speed_sensor_forget(void) { s_spd_bound = false; }

void speed_sensor_get_telem(speed_telem_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->source_ble       = s_spd_ble;
    out->sensor_bound     = s_spd_bound;
    out->sensor_connected = false;
    out->scanning         = s_spd_scanning;
    out->fresh            = false;
    out->trip_km          = s_trip_km;
    out->odo_km           = s_odo_km;
    out->battery          = -1;
}

/* ------------------------------------------------- BLE sensor scans (no fake devices) */
static ble_cadence_scan_cb_t s_cad_cb;
static ble_speed_scan_cb_t   s_spd_cb;
static bms_scan_cb_t         s_bms_cb;
static bool                  s_bms_bound = false, s_bms_scanning = false;

void ble_cadence_client_init(void) { }
void ble_cadence_on_ble_sync(uint8_t t) { (void)t; }
void ble_cadence_scan_start(void) { s_pas_scanning = false; }
void ble_cadence_scan_stop(void) { s_pas_scanning = false; }
void ble_cadence_set_scan_cb(ble_cadence_scan_cb_t cb) { s_cad_cb = cb; }
void ble_cadence_bind(const uint8_t a[6], uint8_t t) { (void)a; (void)t; }
void ble_cadence_forget(void) { s_pas_bound = false; }
bool ble_cadence_is_bound(void) { return s_pas_bound; }

void ble_cadence_get(ble_cadence_state_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->bound    = s_pas_bound;
    out->scanning = s_pas_scanning;
    out->battery  = -1;
}

void ble_speed_client_init(void) { }
void ble_speed_on_ble_sync(uint8_t t) { (void)t; }
void ble_speed_scan_start(void) { s_spd_scanning = false; }
void ble_speed_scan_stop(void) { s_spd_scanning = false; }
void ble_speed_set_scan_cb(ble_speed_scan_cb_t cb) { s_spd_cb = cb; }
void ble_speed_bind(const uint8_t a[6], uint8_t t) { (void)a; (void)t; }
void ble_speed_forget(void) { s_spd_bound = false; }
bool ble_speed_is_bound(void) { return s_spd_bound; }

void ble_speed_get(ble_speed_state_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->bound    = s_spd_bound;
    out->scanning = s_spd_scanning;
}

/* ------------------------------------------------------- JK-BMS (real: disconnected until paired) */

void bms_battery_init(void) { }
void bms_battery_scan_start(void) { s_bms_scanning = false; }
void bms_battery_scan_stop(void) { s_bms_scanning = false; }
void bms_battery_set_scan_cb(bms_scan_cb_t cb) { s_bms_cb = cb; }
void bms_battery_select(const uint8_t a[6], uint8_t t) { (void)a; (void)t; }
void bms_battery_forget(void) { s_bms_bound = false; }
bool bms_battery_is_bound(void) { return s_bms_bound; }

void bms_battery_get(bms_telem_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->bound    = s_bms_bound;
    out->scanning = s_bms_scanning;
}

/* ------------------------------------------------------ VESC live telemetry (real) */

static vesc_setup_values_t s_rt;

const vesc_setup_values_t *vesc_rt_data_get_latest(void)
{
    memset(&s_rt, 0, sizeof s_rt);
    float spd = 0.0f, volts = 0.0f, rem_ah = 0.0f;
    int soc = -1;
    bool ok = false;
    rpi_vesc_get_hud(&spd, NULL, NULL, NULL);
    rpi_vesc_get_battery_pack(&soc, &volts, &rem_ah, &ok);
    if (ok) {
        s_rt.speed         = spd / 3.6f;
        s_rt.v_in          = volts;
        s_rt.battery_level = (soc >= 0) ? ((float)soc / 100.0f) : 0.0f;
        s_rt.uptime_ms     = lv_tick_get();
        s_rt.rx_time       = lv_tick_get();
    }
    return &s_rt;
}

bool     vesc_rt_data_is_fresh(void) { return rpi_vesc_is_connected(); }
void     vesc_rt_data_init(uint8_t id, uint32_t ms) { (void)id; (void)ms; }
void     vesc_rt_data_start(void) { }
void     vesc_rt_data_stop(void) { }
void     vesc_rt_data_request(void) { }
float    vesc_rt_data_get_speed_kmh(void) { float spd = 0.0f; rpi_vesc_get_hud(&spd, NULL, NULL, NULL); return spd; }
float    vesc_rt_data_get_trip_km(void) { return s_trip_km; }
float    vesc_rt_data_get_odometer_km(void) { return s_odo_km; }
float    vesc_rt_data_get_efficiency_whkm(void) { return 0.0f; }
float    vesc_rt_data_get_amp_hours(void) { return 0.0f; }
uint32_t vesc_rt_data_get_uptime_ms(void) { return lv_tick_get(); }

/* components/dev_settings/vesc_odo_persist.c is not compiled into the host
 * build; the odometer dialog and the speed screen stand in on s_odo_km. */
void     odo_persist_init(void) { }
void     odo_persist_seed_m(uint32_t odo_m) { (void)odo_m; }
void     odo_persist_update(uint32_t vesc_odometer_m) { (void)vesc_odometer_m; }
uint32_t odo_persist_get_m(void) { return (uint32_t)(s_odo_km * 1000.0f); }
float    odo_persist_get_km(void) { return s_odo_km; }
bool     odo_persist_has_base(void) { return true; }
void     odo_persist_set_km(float km) { if (km >= 0.0f) s_odo_km = km; }
bool     odo_persist_checkpoint_due(void) { return false; }
void     odo_persist_checkpoint_taken(void) { }

static vesc_io_data_t s_io;
static bool s_io_active;

void vesc_io_data_init(uint8_t id, uint32_t ms) { (void)id; (void)ms; }
void vesc_io_data_set_active(bool on) { s_io_active = on; }
bool vesc_io_data_is_active(void) { return s_io_active; }
bool vesc_io_data_is_fresh(void) { return false; }

const vesc_io_data_t *vesc_io_data_get_latest(void)
{
    memset(&s_io, 0, sizeof s_io);
    return &s_io;
}

/* ------------------------------------------------------------- LISP panel (no fake controls) */
bool vesc_lisp_panel_get_model(vlp_model_t *out)
{
    if (out) memset(out, 0, sizeof *out);
    return false;
}

void vesc_lisp_panel_send_action(uint8_t ctrl_id, float value)
{
    (void)ctrl_id; (void)value;
}

void vesc_lisp_panel_init(uint8_t id) { (void)id; }
void vesc_lisp_panel_set_target(uint8_t id) { (void)id; }
void vesc_lisp_panel_set_enabled(bool en) { (void)en; }
void vesc_lisp_panel_polls_pause(bool p) { (void)p; }
void vesc_lisp_panel_request_ui(void) { }
void vesc_lisp_panel_request_state(void) { }
void vesc_lisp_panel_request_dash(void) { }
void vesc_lisp_panel_set_pas(float a) { (void)a; }
bool vesc_lisp_panel_get_dash(vlp_dash_t *out) { if (out) memset(out, 0, sizeof *out); return false; }

/* --------------------------------------------------------- LISP code store */

static const char *k_fake_lisp =
    "; Demo script served by the simulator's fake VESC.\n"
    "; Long enough to need scrolling, and with the kind of line lengths the\n"
    "; real main.lisp has, which is what the editor's layout has to survive.\n"
    "(define version 6)\n"
    "\n"
    "@const-start\n"
    "(defun clamp (x lo hi) (if (< x lo) lo (if (> x hi) hi x)))\n"
    "\n"
    "(defun throttle-current (adc)\n"
    "    (let ((scaled (* adc (conf-get 'l-current-max))))\n"
    "        (clamp scaled 0 (conf-get 'l-current-max))))\n"
    "\n"
    "(defun motor-control-loop ()\n"
    "    (loopwhile t\n"
    "        (progn\n"
    "            (set-current (max (throttle-current (get-adc 0)) pas-amps))\n"
    "            (sleep 0.05))))\n"
    "@const-end\n"
    "\n"
    "(spawn motor-control-loop)\n";

typedef struct {
    vlc_progress_cb_t     progress;
    vlc_read_done_cb_t    read_done;
    vlc_upload_done_cb_t  up_done;
    void                 *user;
    uint32_t              total;
} lisp_job_t;

static bool s_lisp_busy;

static void lisp_read_finish(void *p)
{
    lisp_job_t *j = p;
    s_lisp_busy = false;
    if (j->progress) j->progress(j->user, j->total, j->total);
    if (j->read_done) j->read_done(j->user, VLC_OK, k_fake_lisp, j->total);
    free(j);
}

static void lisp_upload_finish(void *p)
{
    lisp_job_t *j = p;
    s_lisp_busy = false;
    if (j->progress) j->progress(j->user, j->total, j->total);
    if (j->up_done) j->up_done(j->user, VLC_OK);
    free(j);
}

void vesc_lisp_code_init(uint8_t id) { (void)id; }
void vesc_lisp_code_set_target(uint8_t id) { (void)id; }
bool vesc_lisp_code_busy(void) { return s_lisp_busy; }
void vesc_lisp_code_set_running(bool run) { (void)run; }
bool vesc_lisp_code_repl(const char *e, uint32_t l) { (void)e; (void)l; return true; }

bool vesc_lisp_code_read(vlc_progress_cb_t progress, vlc_read_done_cb_t done, void *user)
{
    if (s_lisp_busy) return false;
    lisp_job_t *j = calloc(1, sizeof *j);
    if (!j) return false;
    s_lisp_busy = true;
    j->progress = progress; j->read_done = done; j->user = user;
    j->total = (uint32_t)strlen(k_fake_lisp);
    if (progress) progress(user, 0, j->total);
    sim_later(lisp_read_finish, j, 400);
    return true;
}

bool vesc_lisp_code_upload(const char *code, uint32_t len, bool run_after,
                           vlc_progress_cb_t progress, vlc_upload_done_cb_t done,
                           void *user)
{
    (void)code; (void)run_after;
    if (s_lisp_busy) return false;
    lisp_job_t *j = calloc(1, sizeof *j);
    if (!j) return false;
    s_lisp_busy = true;
    j->progress = progress; j->up_done = done; j->user = user;
    j->total = len ? len : 1;
    if (progress) progress(user, 0, j->total);
    sim_later(lisp_upload_finish, j, 500);
    return true;
}

/* ------------------------------------------------- fake CAN config transport
 *
 * vct_* is the whole boundary between the config runtime and the CAN bus, so
 * faking these seven functions gets the firmware's real runtime, real
 * parameter tables and real (de)serializer running on the host. A read is
 * answered out of the table's own firmware defaults — the same numbers a
 * freshly flashed VESC would report — and a write is accepted.
 */

#include "vesc_can/buffer.h"
#include "vesc_can/vesc_datatypes.h"
#include "vesc_config_priv.h"

/* The firmware version the fake VESC reports. 7.00 is what the tables call the
 * newest baked version, and what Alexey's controllers run. */
#define SIM_FW_MAJOR 7
#define SIM_FW_MINOR 0

/* One request in flight, like the real transport. */
static bool s_vct_busy;

typedef struct {
    vct_cb_t          cb;
    vct_fw_cb_t       fw_cb;
    vct_detect_cb_t   det_cb;
    vct_raw_cb_t      raw_cb;
    void             *user;
    const vc_table_t *table;
    vc_value_t       *vals_out;
    uint8_t           cmd;
    uint8_t           payload[16];
    unsigned int      payload_len;
} vct_job_t;

static void vct_finish_get(void *p)
{
    vct_job_t *j = p;
    s_vct_busy = false;
    if (j->table && j->vals_out) vesc_config_load_defaults(j->table, j->vals_out);
    if (j->cb) j->cb(VC_OK, j->user);
    free(j);
}

static void vct_finish_plain(void *p)
{
    vct_job_t *j = p;
    s_vct_busy = false;
    if (j->cb) j->cb(VC_OK, j->user);
    free(j);
}

static void vct_finish_fw(void *p)
{
    vct_job_t *j = p;
    s_vct_busy = false;
    if (j->fw_cb) j->fw_cb(SIM_FW_MAJOR, SIM_FW_MINOR, true, j->user);
    free(j);
}

static void vct_finish_detect(void *p)
{
    vct_job_t *j = p;
    s_vct_busy = false;
    if (j->det_cb) j->det_cb(1, j->user);   /* one motor detected */
    free(j);
}

static void vct_finish_raw(void *p)
{
    vct_job_t *j = p;
    s_vct_busy = false;
    if (j->raw_cb) j->raw_cb(1, j->payload, j->payload_len, j->user);
    free(j);
}

static vct_job_t *vct_job_new(void *user)
{
    if (s_vct_busy) return NULL;
    vct_job_t *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    s_vct_busy = true;
    j->user = user;
    return j;
}

void vct_init(void) { }
bool vct_busy(void) { return s_vct_busy; }
void vesc_config_set_target(uint8_t controller_id) { (void)controller_id; }

bool vesc_config_transport_process_response(const uint8_t *d, unsigned int l)
{
    (void)d; (void)l;
    return false;
}

vc_result_t vct_get(const vc_table_t *t, bool defaults, vc_value_t *vals_out,
                    vct_cb_t cb, void *user)
{
    (void)defaults;
    vct_job_t *j = vct_job_new(user);
    if (!j) return VC_ERR_BUSY;
    j->cb = cb; j->table = t; j->vals_out = vals_out;
    sim_later(vct_finish_get, j, 350);      /* long enough to see the spinner */
    return VC_OK;
}

vc_result_t vct_set(const vc_table_t *t, const vc_value_t *vals,
                    vct_cb_t cb, void *user)
{
    (void)t; (void)vals;
    vct_job_t *j = vct_job_new(user);
    if (!j) return VC_ERR_BUSY;
    j->cb = cb;
    sim_later(vct_finish_plain, j, 350);
    return VC_OK;
}

vc_result_t vct_probe_fw(vct_fw_cb_t cb, void *user)
{
    vct_job_t *j = vct_job_new(user);
    if (!j) return VC_ERR_BUSY;
    j->fw_cb = cb;
    sim_later(vct_finish_fw, j, 200);
    return VC_OK;
}

vc_result_t vct_detect_foc(bool detect_can, double max_power_loss, double min_current_in,
                           double max_current_in, double openloop_rpm, double sl_erpm,
                           vct_detect_cb_t cb, void *user)
{
    (void)detect_can; (void)max_power_loss; (void)min_current_in;
    (void)max_current_in; (void)openloop_rpm; (void)sl_erpm;
    vct_job_t *j = vct_job_new(user);
    if (!j) return VC_ERR_BUSY;
    j->det_cb = cb;
    sim_later(vct_finish_detect, j, 1500);  /* a real detection spins the motor */
    return VC_OK;
}

vc_result_t vct_request_raw(uint8_t cmd, const uint8_t *body, unsigned int body_len,
                            unsigned int timeout_ms, vct_raw_cb_t cb, void *user)
{
    (void)body; (void)body_len; (void)timeout_ms;
    vct_job_t *j = vct_job_new(user);
    if (!j) return VC_ERR_BUSY;
    j->raw_cb = cb;
    j->cmd = cmd;

    /* Plausible measurements, in the wire scaling the runtime expects. */
    int32_t ind = 0;
    switch (cmd) {
    case COMM_DETECT_MOTOR_R_L:
        buffer_append_int32(j->payload, (int32_t)(0.0185 * 1e6), &ind);   /* 18.5 mOhm */
        buffer_append_int32(j->payload, (int32_t)(24.0 * 1e3), &ind);     /* 24 uH */
        buffer_append_int32(j->payload, (int32_t)(1.5 * 1e3), &ind);      /* Ld-Lq */
        break;
    case COMM_DETECT_MOTOR_FLUX_LINKAGE_OPENLOOP:
        buffer_append_int32(j->payload, (int32_t)(0.0081 * 1e7), &ind);   /* 8.1 mWb */
        break;
    case COMM_DETECT_ENCODER:
        buffer_append_int32(j->payload, (int32_t)(142.5 * 1e6), &ind);    /* offset */
        buffer_append_int32(j->payload, (int32_t)(7.0 * 1e6), &ind);      /* ratio */
        j->payload[ind++] = 0;                                            /* inverted */
        break;
    case COMM_DETECT_HALL_FOC: {
        static const uint8_t hall[9] = { 255, 1, 3, 2, 5, 6, 4, 255, 0 };
        memcpy(j->payload, hall, sizeof hall);
        ind = (int32_t)sizeof hall;
        break;
    }
    default:
        break;
    }
    j->payload_len = (unsigned int)ind;
    sim_later(vct_finish_raw, j, 900);
    return VC_OK;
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

/* ------------------------------------------------------- VESC link (real: disconnected) */
static ble_vesc_scan_cb_t s_vesc_scan_cb;
void ble_vesc_set_scan_cb(ble_vesc_scan_cb_t cb) { s_vesc_scan_cb = cb; }
void ble_vesc_scan_start(void) { }
void ble_vesc_scan_stop(void) { }
void vesc_ble_link_select(const uint8_t a[6], uint8_t t) { (void)a; (void)t; }
void vesc_ble_link_forget(void) { }

void vesc_ble_link_get_telem(vesc_ble_telem_t *out)
{
    if (out) memset(out, 0, sizeof *out);
}

/* ------------------------------------------------------ CAN scan (no fake devices) */
static can_scan_status_t s_sim_scan;

bool can_scan_start(uint16_t restore_kbps)
{
    memset(&s_sim_scan, 0, sizeof s_sim_scan);
    s_sim_scan.done = true;
    s_sim_scan.speed_kbps = restore_kbps;
    s_sim_scan.total_ids = 254;
    s_sim_scan.progress = 254;
    return true;
}
void can_scan_stop(void) { s_sim_scan.running = false; s_sim_scan.done = true; }
void can_scan_stop_wait(void) { can_scan_stop(); }
bool can_scan_is_running(void) { return false; }
void can_scan_get_status(can_scan_status_t *out)
{
    if (out) *out = s_sim_scan;
}

/* ---------------------------------------------------- CAN debug (real can0 presence) */
bool comm_can_is_running(void)
{
    return access("/sys/class/net/can0", F_OK) == 0;
}

bool comm_can_get_stats(can_bus_stats_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof *out);
    out->running = comm_can_is_running();
    out->state = out->running ? 1 : 0;
    out->speed_kbps = 500;
    return out->running;
}

size_t comm_can_log_read(can_frame_t *out, size_t max)
{
    (void)out; (void)max;
    return 0;
}
