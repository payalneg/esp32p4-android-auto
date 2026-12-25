#ifndef RPI_SETTINGS_H
#define RPI_SETTINGS_H

void rpi_settings_load(void);
void rpi_settings_start_autosave(void);
void rpi_settings_save_now(void);

/* Returns human-readable board model from /proc/device-tree/model (e.g. "RPi 3B", "RPi 3A+"). */
const char *rpi_get_board_model(void);

#endif /* RPI_SETTINGS_H */
