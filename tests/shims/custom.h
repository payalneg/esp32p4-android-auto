#ifndef TEST_SHIM_CUSTOM_H
#define TEST_SHIM_CUSTOM_H

#include <stdbool.h>
#include <stdint.h>

void update_speed(float v);
void update_current(float v);
void update_motor_current(float v);
void update_battery_proc(float v);
void update_amp_hours(float v);
void update_battery_voltage(float v);
void update_temp_fet(float v);
void update_temp_motor(float v);
void update_battery_temp(float v);
void update_trip(float v);
void update_range(float v);
void update_odometer(float v);
void update_uptime(uint32_t v);
void update_fps(int v);
void update_esc_connection_status(bool connected);
void update_cruise_control_status(bool active);
void hide_mode_text(void);

#endif
