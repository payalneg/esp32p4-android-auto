#include "rpi_aa_bt.h"
#include <stdint.h>
#include <stddef.h>
void rpi_aa_manual_done(void) {}
bool rpi_aa_manual_window(void) { return false; }
void rpi_aa_bt_start(void) {}
void rpi_aa_bt_stop(void) {}
const char *rpi_aa_bt_status(void) { return "Android Auto pairing not enabled on TF811"; }
const char *rpi_aa_bt_ssid(void) { return "TF811"; }
bool rpi_aa_bt_is_connecting(void) { return false; }
bool rpi_aa_bt_is_pairing(void) { return false; }
int rpi_aa_bt_saved_phone_state(void) { return 0; }
void aa_pair_toggle(void) {}
void aa_reconnect_manual(void) {}
#ifndef RPI_HAVE_DBUS
bool rpi_ble_vesc_send_payload(uint8_t target_id,const uint8_t *payload,size_t len) {(void)target_id;(void)payload;(void)len;return false;}

#endif
