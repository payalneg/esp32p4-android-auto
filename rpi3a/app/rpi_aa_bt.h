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
/* -1 = checking, 0 = none, 1 or 2 = saved phone(s). */
int rpi_aa_bt_saved_phone_state(void);
void rpi_aa_next_phone(void);
void rpi_aa_phone_caption(char *buf, unsigned len);
void aa_pair_toggle(void);
bool aa_forget_phone_supported(void);
void aa_forget_phone(void);
const char *rpi_aa_forget_feedback(void);

#endif /* RPI_AA_BT_H */
