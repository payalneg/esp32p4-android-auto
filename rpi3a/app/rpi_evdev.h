#ifndef RPI_EVDEV_H
#define RPI_EVDEV_H

#include "lvgl/lvgl.h"
#include <stdbool.h>

typedef void (*rpi_three_finger_cb_t)(void);

bool rpi_evdev_init(const char *dev_path, rpi_three_finger_cb_t three_finger_cb);
void rpi_evdev_deinit(void);
lv_indev_t *rpi_evdev_register_lvgl(void);
int rpi_evdev_get_fd(void);
void rpi_evdev_poll_aa(void);

#endif /* RPI_EVDEV_H */
