#pragma once
#include <stdint.h>
#include "esp_err.h"
void rpi_video_begin_session(void);
esp_err_t rpi_video_show_yuv420_planes(const uint8_t *y,const uint8_t *u,const uint8_t *v,
        unsigned ys,unsigned us,unsigned vs,unsigned uv_step,unsigned width,unsigned height);
