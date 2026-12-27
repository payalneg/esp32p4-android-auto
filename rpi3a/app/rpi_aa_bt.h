#ifndef RPI_AA_BT_H
#define RPI_AA_BT_H

#include <stdbool.h>

bool rpi_aa_manual_window(void);
void rpi_aa_manual_done(void);
void rpi_aa_bt_start(void);
void rpi_aa_bt_stop(void);
const char *rpi_aa_bt_status(void);
const char *rpi_aa_bt_ssid(void);
bool rpi_aa_bt_is_connecting(void);
bool rpi_aa_bt_is_pairing(void);
void aa_pair_toggle(void);

#endif /* RPI_AA_BT_H */
