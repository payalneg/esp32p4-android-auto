#pragma once

#include "pal_err.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* LVGL UI thread lock (bsp_display_lock/unlock on ESP32, single-threaded no-op or mutex on Linux). */
bool pal_ui_lock(uint32_t timeout_ms);
void pal_ui_unlock(void);

/* Persistent storage mount point (microSD on ESP32, /vescfs on Linux). */
const char *pal_storage_root(void);
pal_err_t   pal_storage_mount(void);

#ifdef __cplusplus
}
#endif
