#pragma once
/* Host shim for the tiny slice of the Waveshare BSP that main/files_screen.c
 * touches. The simulator has no SD hardware and no LVGL task lock, so the
 * fake backend answers both below. */
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

esp_err_t bsp_sdcard_mount(void);
esp_err_t bsp_display_lock(uint32_t timeout_ms);
void      bsp_display_unlock(void);

/* BSD string helpers the firmware gets from newlib; MSVCRT has no strlcpy. */
size_t strlcpy(char *dst, const char *src, size_t sz);
size_t strlcat(char *dst, const char *src, size_t sz);
