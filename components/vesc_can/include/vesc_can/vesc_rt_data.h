/*
    Copyright 2025 Super VESC Display
    Copyright 2026 Adapted to ESP-IDF for ESP32-P4

    Periodic VESC RT-data poller. Sends COMM_GET_VALUES_SETUP_SELECTIVE
    to a target VESC over CAN at a configurable interval and parses
    the response into a vesc_setup_values_t snapshot.
*/

#pragma once

#include "esp_err.h"
#include "vesc_can/vesc_datatypes.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialise internal state. Safe to call multiple times. */
void vesc_rt_data_init(uint8_t target_vesc_id, uint32_t poll_interval_ms);

/* Pump the poller. Either call vesc_rt_data_loop() periodically from
 * a task you already have, or call vesc_rt_data_start_task() once to
 * spawn a dedicated FreeRTOS task that drives it. */
void      vesc_rt_data_loop(void);
esp_err_t vesc_rt_data_start_task(void);

/* Add a poll callback to the single VESC poll task's cycle (~50 Hz; each
 * callback owns its own interval gate, exactly like the built-in loops).
 *
 * This exists so code that must not be a dependency of this component can
 * still poll on the one task that owns request serialisation — the second-head
 * temperature poll lives in dev_settings, which already depends on vesc_can.
 * Up to VESC_RT_AUX_LOOPS of them; extra registrations are ignored. */
#define VESC_RT_AUX_LOOPS 4
typedef void (*vesc_rt_aux_loop_t)(void);
void vesc_rt_data_register_aux_loop(vesc_rt_aux_loop_t fn);

void vesc_rt_data_start(void);
void vesc_rt_data_stop(void);

/* Hold the whole poll task off the bus while bus ownership is being changed
 * under it (the CAN scan sweeps bitrates/ids and re-installs the TWAI driver).
 * Does not touch s_active: clearing the flag resumes the previous state. */
void vesc_rt_data_set_suspended(bool suspended);

/* Manual one-shot request. */
void vesc_rt_data_request(void);

/* Hook this from the comm_can packet handler (e.g. via a wrapper
 * that also forwards to BLE in the future). Filters by command byte,
 * so passing every packet is fine. */
void vesc_rt_data_process_response(const uint8_t *data, unsigned int len);

/* Replace the live snapshot with a fully-formed one. Bypasses the CAN
 * parser entirely — used by the VESC emulator (vesc_sim.c) to drive the
 * dashboard without a real controller. Stamps rx_time so is_fresh()==true. */
void vesc_rt_data_inject(const vesc_setup_values_t *src);

/* Latest snapshot. Always non-NULL; use vesc_rt_data_is_fresh() to
 * tell whether it's up-to-date. */
const vesc_setup_values_t *vesc_rt_data_get_latest(void);
bool                       vesc_rt_data_is_fresh(void);

/* Convenience getters used by the dashboard. */
float    vesc_rt_data_get_speed_kmh(void);
float    vesc_rt_data_get_trip_km(void);
/* Range from VESC setup telemetry; NAN until usable and fresh. */
float vesc_rt_data_get_direct_range_km(void);
float    vesc_rt_data_get_odometer_km(void);
float    vesc_rt_data_get_efficiency_whkm(void);
float    vesc_rt_data_get_amp_hours(void);
uint32_t vesc_rt_data_get_uptime_ms(void);

#ifdef __cplusplus
}
#endif
