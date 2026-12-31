#ifndef RPI_FBDEV_H
#define RPI_FBDEV_H

#include "lvgl/lvgl.h"
#include <stdbool.h>
#include <stdint.h>

bool rpi_fbdev_init(const char *fb_path);
void rpi_fbdev_deinit(void);
lv_disp_t *rpi_fbdev_register_lvgl(void);
uint8_t *rpi_fbdev_get_mem(uint32_t *out_w, uint32_t *out_h, uint32_t *out_stride);
/* Present a logical XRGB8888 frame; backend applies board geometry/pixel format. */
bool rpi_fbdev_present_video(const uint32_t *pixels, uint32_t w, uint32_t h);
void rpi_fbdev_set_video_active(bool active);
bool rpi_fbdev_is_video_active(void);

void rpi_fbdev_set_flip(bool flip);
bool rpi_fbdev_get_flip(void);
uint32_t rpi_fbdev_take_frame_count(void);

#endif /* RPI_FBDEV_H */
