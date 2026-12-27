#ifndef RPI_VESC_H
#define RPI_VESC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "vesc_can/vesc_datatypes.h"

void rpi_vesc_start(void);
void rpi_vesc_stop(void);
bool rpi_vesc_is_connected(void);
void rpi_vesc_get_hud(float *speed_kmh, int *batt_pct, bool *batt_valid, bool *cc_active);
void rpi_vesc_get_battery_pack(int *soc_pct, float *volts, float *rem_ah, bool *valid);
void rpi_vesc_fill_setup_values(vesc_setup_values_t *out);
void rpi_vesc_nus_rx(const uint8_t *data, size_t len);
void rpi_vesc_feed_packet(const uint8_t *payload, int len);
void rpi_vesc_send_payload(const uint8_t *payload, size_t len, bool no_reply);
void rpi_vesc_send_payload_to(uint8_t target_id, const uint8_t *payload, size_t len, bool no_reply);
void rpi_vesc_apply_can_bitrate(uint8_t speed_index);
void rpi_vesc_get_can_status(char *out, size_t cap, bool *ok);

#endif /* RPI_VESC_H */
