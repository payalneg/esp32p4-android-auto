#ifndef RPI_FBDEV_H
#define RPI_FBDEV_H

#include "lvgl/lvgl.h"
#include <stdbool.h>

bool rpi_fbdev_init(const char *fb_path);
void rpi_fbdev_deinit(void);
lv_disp_t *rpi_fbdev_register_lvgl(void);

#endif /* RPI_FBDEV_H */
