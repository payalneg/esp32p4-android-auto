#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Neutral platform error code. Numeric values match ESP-IDF esp_err_t so
 * ESP32 callers checking `== ESP_OK` work seamlessly. */
typedef int pal_err_t;

#define PAL_OK                0
#define PAL_FAIL             (-1)
#define PAL_ERR_NO_MEM        0x101
#define PAL_ERR_INVALID_ARG   0x102
#define PAL_ERR_INVALID_STATE 0x103

#ifdef __cplusplus
}
#endif
