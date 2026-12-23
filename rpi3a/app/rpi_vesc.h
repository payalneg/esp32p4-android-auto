#ifndef RPI_VESC_H
#define RPI_VESC_H

#include <stdbool.h>

void rpi_vesc_start(void);
void rpi_vesc_stop(void);
bool rpi_vesc_is_connected(void);
void rpi_vesc_get_hud(float *speed_kmh, int *batt_pct, bool *batt_valid, bool *cc_active);
void rpi_vesc_get_battery_pack(int *soc_pct, float *volts, float *rem_ah, bool *valid);

#endif /* RPI_VESC_H */
