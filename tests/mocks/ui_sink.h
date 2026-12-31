#ifndef TEST_UI_SINK_H
#define TEST_UI_SINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bms_battery.h"
#include "lvgl/lvgl.h"

typedef struct {
    float    speed;
    float    current;
    float    motor_current;
    float    battery_proc;
    float    amp_hours;
    float    battery_voltage;
    float    temp_fet;
    float    temp_motor;
    float    battery_temp;
    float    trip;
    float    range;
    float    odometer;
    uint32_t uptime;
    int      fps;
    bool     esc_connected;
    bool     cruise_active;
    bool     mode_hidden;

    int      calls_speed;
    int      calls_battery_proc;
    int      calls_amp_hours;
    int      calls_battery_voltage;
    int      calls_range;
    int      calls_trip;
    int      calls_battery_temp;
    int      calls_esc_status;

    /* Last NUS TX packet sent via rpi_ble_gatt_notify_nus_tx */
    uint8_t  last_nus_tx[2064];
    size_t   last_nus_tx_len;
    int      calls_nus_tx;
} ui_sink_t;

extern ui_sink_t g_ui;

void ui_sink_reset(void);
void ui_sink_set_demo(bool active);
void ui_sink_set_bms(const bms_telem_t *bms);
void ui_sink_clear_bms(void);
bool ui_sink_bms_provider(float *soc, float *remaining_ah, float *full_ah);

#endif /* TEST_UI_SINK_H */
