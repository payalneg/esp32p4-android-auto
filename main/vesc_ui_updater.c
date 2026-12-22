#include "vesc_ui_updater.h"

#include <math.h>
#include <time.h>

#include "ble_host.h"
#include "config.h"
#include "notif_bridge.h"
#include "bsp/esp-bsp.h"
#include "dev_settings.h"
#include "esp_log.h"
#include "lvgl.h"
#include "ui_mode.h"
#include "vesc_battery_calc.h"
#include "vesc_can/vesc_lisp_poll.h"
#include "vesc_can/vesc_lisp_panel.h"
#include "vesc_can/vesc_rt_data.h"
#include "speed_sensor.h"
#include "vesc_trip_persist.h"
#include "vesc_odo_persist.h"
#include "vesc_head2.h"
#include "trip_log.h"
#include "dashboard_theme.h"

/* GUI Guider's custom.h is generated C++-friendly but pure C. The
 * widget update functions live in Super_VESC_Display/custom/custom.c
 * which is built as part of vesc_ui. */
#include "custom.h"

static const char *TAG = "vesc_ui_upd";

static lv_timer_t *s_timer;
static bool        s_zeros_pushed;

/* Range estimator state — ported from Super_VESC_Display/src/vesc_rt_data.cpp.
 * Recalculates remaining range each 100 m or 0.1 Ah so the displayed value
 * stays stable on flat ground but tracks consumption in real time when the
 * load changes. Lives here rather than in vesc_can because the math needs
 * both trip_persist (Ah consumed, km travelled) and battery_calc (remaining
 * Ah), and the UI updater is the only consumer. */
#define RANGE_UPDATE_DISTANCE_M  100.0f
#define RANGE_UPDATE_AH          0.1f
/* Ceiling for the displayed estimate. Any ride light enough to compute a
 * four-digit range (coasting downhill, pedalling an e-bike, a trip total that
 * momentarily disagrees with the Ah total) says "plenty left", not a number
 * worth printing — and a wide value overflows the dashboard's range field. */
#define RANGE_MAX_KM             999.9f

static float s_range_last_dist_km;
static float s_range_last_ah;
static float s_range_cached_km;
static bool  s_range_initialized;

static float compute_range_km(void)
{
    float distance_km = trip_persist_get_trip_km();
    float consumed_ah = trip_persist_get_amp_hours();
    float remaining_ah = battery_calc_get_remaining_ah();

    /* No honest "how much is left" (BMS offline/stale in BMS mode, no pack at
     * all): the cached figure belongs to a different moment, so show N/A
     * rather than a range from the wrong gauge. Drop the "initialized" latch
     * so the next real reading recalculates at once instead of waiting for
     * another 100 m. */
    if (!isfinite(remaining_ah) || !isfinite(consumed_ah) ||
        !isfinite(distance_km)) {
        s_range_cached_km   = NAN;
        s_range_initialized = false;
        return NAN;
    }

    if (distance_km < 0.1f) {
        s_range_cached_km   = 0.0f;
        s_range_initialized = false;
        return 0.0f;
    }

    float dist_delta_m = (distance_km - s_range_last_dist_km) * 1000.0f;
    float ah_delta     = consumed_ah  - s_range_last_ah;
    bool  recalc = !s_range_initialized ||
                   dist_delta_m >= RANGE_UPDATE_DISTANCE_M ||
                   ah_delta     >= RANGE_UPDATE_AH;

    if (recalc) {
        float ah_per_km = consumed_ah / distance_km;
        /* Negative / near-zero consumption (regen, sensor noise) makes the
         * range divisor blow up; cap at a sentinel large value instead so
         * the UI shows something stable rather than INF. */
        float est = (ah_per_km < 0.01f) ? RANGE_MAX_KM : (remaining_ah / ah_per_km);
        if (est > RANGE_MAX_KM) est = RANGE_MAX_KM;
        if (est < 0.0f)         est = 0.0f;
        s_range_cached_km    = est;
        s_range_last_dist_km = distance_km;
        s_range_last_ah      = consumed_ah;
        s_range_initialized  = true;
    }
    return s_range_cached_km;
}

static void push_zeros_locked(void)
{
    update_speed(0.0f);
    update_current(0.0f);
    /* With the pack as the selected source, "no reading yet" is N/A, not 0 %.
     * Other modes keep the historical zero placeholder. */
    update_battery_proc(settings_get_battery_calc_mode() == BATTERY_CALC_MODE_BMS
                            ? NAN : 0.0f);
    update_trip(0.0f);
    update_range(settings_get_battery_calc_mode() == BATTERY_CALC_MODE_DIRECT
                     ? NAN : 0.0f);
    update_temp_fet(0.0f);
    update_temp_motor(0.0f);
    update_amp_hours(battery_calc_display_amp_hours(0.0f, 0.0f, 0.0f));
    update_battery_temp(0.0f);
    update_battery_voltage(0.0f);
    /* Lifetime distance is not a "zero when the ESC is silent" value — it is
     * stored here, so keep showing it. */
    update_odometer(odo_persist_get_km());
    update_fps(0);
}

static void push_rt_locked(void)
{
    /* "ESC NOT CONNECTED" if EITHER head is silent: the primary poll (head1)
     * must be fresh AND — when a second head is configured — its passive CAN
     * STATUS must be fresh too. vesc_head2_is_fresh() is always false when the
     * second head is disabled, so the term is gated on the setting. */
    bool fresh = vesc_rt_data_is_fresh() &&
                 (!settings_get_second_head_enabled() || vesc_head2_is_fresh());
    update_esc_connection_status(fresh);

    /* BLE wheel sensor as the speed source: speed/trip/odometer come from
     * the local integrator and must keep updating even when the VESC is
     * silent (that's the point of the sensor) — so they run BEFORE the
     * freshness gate; the VESC-fed equivalents below are skipped instead.
     * The "ESC NOT CONNECTED" banner still reflects the VESC — motor data
     * really is gone. */
    bool ble_src = speed_source_is_ble();
    if (ble_src) {
        update_speed(speed_sensor_get_kmh());
        update_trip(speed_sensor_get_trip_km());
        update_odometer(speed_sensor_get_odometer_km());
    } else {
        /* The lifetime odometer is stored on this display (vesc_odo_persist),
         * not read live from the controller — so it is valid with the ESC
         * silent, and an edit made in Settings shows up as soon as the
         * dashboard is back. */
        update_odometer(odo_persist_get_km());
    }

    const int battery_mode = settings_get_battery_calc_mode();
    if (!fresh) {
        /* A JK-BMS is an independent telemetry source: its SOC / remaining Ah
         * and the range derived from them stay meaningful while the ESC is
         * silent. Current, power and temperatures still need the VESC, so
         * those hold their last values behind the "ESC NOT CONNECTED" banner. */
        if (battery_mode == BATTERY_CALC_MODE_DIRECT) {
            s_range_initialized = false;
            update_range(vesc_rt_data_get_direct_range_km());
        } else if (battery_mode == BATTERY_CALC_MODE_BMS) {
            if (battery_calc_bms_fresh()) {
                update_battery_proc(battery_calc_display_percentage(0, 0, 0));
                update_range(compute_range_km());
                update_amp_hours(battery_calc_display_amp_hours(0.0f, 0.0f, 0.0f));
            } else {
                /* Pack offline: do not leave the last SOC frozen on screen —
                 * and the range/remaining-Ah derived from it are just as
                 * stale, so they go N/A too. */
                update_battery_proc(NAN);
                update_range(NAN);
                update_amp_hours(battery_calc_display_amp_hours(0.0f, 0.0f, 0.0f));
            }
        }
        return;
    }

    const vesc_setup_values_t *rt = vesc_rt_data_get_latest();

    /* Once per boot, on the first valid reading: if the pack voltage jumped up
     * since the last power-on, the battery was charged/swapped → roll the trip
     * over. Saves/compares the voltage only at startup; no-op afterwards. Runs
     * before trip_persist_update so the reset establishes this session's
     * baseline before the first raw counters are folded in. */
    battery_calc_voltage_boot_check(rt->v_in);

    /* Feed trip-persist before reading any persistent counter — that way
     * trip_persist sees the latest raw VESC values and we get monotonic
     * totals back on the line below. tachometer_abs is meters; uptime_ms is
     * the VESC's own uptime which resets on reboot.
     *
     * Amp-hours go in NET — discharged minus regenerated — which is what the
     * battery percentage has always used. The consumption readout used the
     * gross counter, so on a ride with any braking the two disagreed on the
     * same screen: 4.8 Ah "used" out of 18 next to 78 % left, which is 4.0 Ah
     * net. The pack only ever loses the net figure, so that is the honest one
     * to show. (A descent can make it briefly negative; that is the truth
     * too.) */
    trip_persist_update(rt->tachometer_abs,
                        rt->amp_hours - rt->amp_hours_charged,
                        rt->uptime_ms);
    /* Lifetime odometer: only the first reading of a boot is used (to adopt the
     * controller's counter when the log had no base); after that the mirror
     * runs on trip_persist, which already survives VESC reboots. */
    odo_persist_update(rt->odometer);
    trip_log_tick(rt);   /* per-trip history on the triplog partition (throttled to 10 s) */

    if (!ble_src) update_speed(vesc_rt_data_get_speed_kmh());
    update_current(rt->current_in);
    update_motor_current(rt->current_motor);
    /* battery_level is 0..1 in VESC protocol → display wants percent.
     * battery_calc_display_percentage picks Smart vs Direct per the setting —
     * the same helper the AA HUD and trip log use, so all three agree. */
    update_battery_proc(battery_calc_display_percentage(rt->battery_level, rt->amp_hours, rt->amp_hours_charged));
    /* Trip / Ah / uptime come from trip_persist so they survive VESC reboots
     * — the raw counters get reset to 0 by the controller, which would make
     * the dashboard appear to jump backwards. trip_persist folds those
     * resets into a running offset. */
    if (!ble_src) update_trip(trip_persist_get_trip_km());
    if (battery_mode == BATTERY_CALC_MODE_DIRECT) {
        s_range_initialized = false; /* Recompute when switching back. */
        update_range(vesc_rt_data_get_direct_range_km());
    } else {
        update_range(compute_range_km());
    }
    update_temp_fet(rt->temp_mos);
    update_temp_motor(rt->temp_motor);
    update_amp_hours(battery_calc_display_amp_hours(rt->battery_level,
                                                    rt->amp_hours,
                                                    rt->amp_hours_charged));
    update_battery_temp(rt->temp_mos);
    update_battery_voltage(rt->v_in);
    update_uptime(trip_persist_get_uptime_ms());
}

/* Pull cruise-control + ride-profile state from the Lisp app. These used to
 * come from COMM_LISP_GET_STATS, but the VESC caps that monitor at 18 variables
 * and the script has more globals than that, so the values we need fell out of
 * the reported set. They now arrive over the panel's COMM_CUSTOM_APP_DATA
 * channel (DASH packet) which has no such limit — see vesc_lisp_panel.
 * get_dash returns false until the first reply, in which case the dashboard
 * keeps showing CC off, which is the right default. */
static void push_cruise_locked(void)
{
    vlp_dash_t d;
    if (!vesc_lisp_panel_get_dash(&d)) {
        /* No Lisp cruise/profile data — e.g. a plain VESC without lisp/main.lisp.
         * Cruise + ride-mode simply don't exist there, so hide both widgets
         * instead of leaving the "MODE" placeholder; the rest of the dashboard
         * (speed/battery/… from COMM_GET_VALUES) works on any VESC regardless. */
        hide_mode_text();
        update_cruise_control_status(false);
        return;
    }

    /* Current ride profile (eco / normal / sport, …) → label. */
    update_mode_text((uint8_t)d.current_profile);

    update_cruise_control_status(d.cruise_active);

    /* Speed text only matters when CC is engaged. speed_kmh = rpm / rpm-per-ms
     * * 3.6; rpm-per-ms is computed on the VESC (motor poles / wheel diameter). */
    if (d.cruise_active && d.rpm_per_ms > 0.1f) {
        update_cruise_speed(d.cruise_rpm / d.rpm_per_ms * 3.6f);
    }
}

/* Runs inside lv_timer_handler() with the LVGL lock already held — zero
 * contention with the render task (it's the same task). 10 Hz is plenty
 * for a dashboard; numeric fields don't benefit from higher refresh. */
static void updater_lv_timer_cb(lv_timer_t *t)
{
    (void)t;

    /* An odometer checkpoint made outside the sample cadence (the rider set the
     * number in Settings, or a trip reset folded a trip into the base) is
     * queued here rather than in push_rt_locked(): the Settings dialog runs
     * with the dashboard off-screen and the ESC possibly silent, and both would
     * otherwise delay the write. Non-blocking — it only fills the trip writer's
     * queue. */
    trip_log_odo_flush();

    /* Only write dashboard widgets while the dashboard is the active screen.
     * These setters target widgets that live on the dashboard screen; when
     * Settings / Statistics / the LISP editor / AA video / idle is showing,
     * writing them invalidates off-screen dashboard widgets. In full-refresh
     * mode that was just wasted work, but in DIRECT (partial) mode the adapter
     * redraws those dirty regions and the dashboard values bleed through the
     * active screen ("values appear/disappear" over Settings). Skip entirely
     * when off-dashboard; on return, lv_scr_load repaints the dashboard fully
     * and the next tick (100 ms) refreshes the numbers. */
    if (lv_scr_act() != dashboard_theme_active_screen()) {
        return;
    }

    /* BT icon reflects the real NimBLE host state regardless of demo —
     * cockpit_demo_tick no longer touches it, so no writer conflict.
     * update_ble_status dedups internally. */
    update_ble_status(ble_host_is_connected());

#if ENABLE_WALL_CLOCK
    /* Wall-clock label — RTC-only (no NVS fallback). Whether time(NULL)
     * survives USB-unplug depends on the vbat_routing poke. */
    uint32_t sod = settings_get_clock_secs_of_day();
    update_cur_time((int)(sod / 3600u),
                    (int)((sod / 60u) % 60u),
                    (int)(sod % 60u));
#else
    /* Coin-cell-free clock: the companion app pushes "HH:MM" over BLE
     * every 15 s. Show the label only while updates are fresh; it hides
     * itself after the 30 s TTL inside notif_bridge expires (phone gone,
     * BLE dropped, or feature unsupported). */
    int clk_h, clk_m;
    if (notif_bridge_get_phone_time(&clk_h, &clk_m)) {
        update_cur_time_hm(clk_h, clk_m);
    } else {
        hide_cur_time();
    }
#endif

    /* Demo mode (Settings → Demo mode) drives the rest of the setters
     * from cockpit_demo_tick. Skip the RT pump so it doesn't overwrite
     * demo values with zeros every 100 ms. When demo turns off, force
     * zeros once so stale demo numbers don't linger. */
    if (dashboard_demo_is_active()) {
        s_zeros_pushed = false;
        return;
    }
    if (!s_zeros_pushed) {
        push_zeros_locked();
        s_zeros_pushed = true;
    }
    push_rt_locked();
    push_cruise_locked();
}

esp_err_t vesc_ui_updater_start(void)
{
    if (s_timer) return ESP_OK;
    if (bsp_display_lock(2000) != ESP_OK) {
        ESP_LOGE(TAG, "lvgl lock timeout — cannot register update timer");
        return ESP_FAIL;
    }
    s_timer = lv_timer_create(updater_lv_timer_cb, 100, NULL);
    bsp_display_unlock();
    if (!s_timer) {
        ESP_LOGE(TAG, "lv_timer_create failed");
        return ESP_FAIL;
    }
    return ESP_OK;
}
