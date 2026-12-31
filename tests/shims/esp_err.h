#ifndef TEST_SHIM_ESP_ERR_H
#define TEST_SHIM_ESP_ERR_H

#include <stdint.h>

typedef int32_t esp_err_t;

#define ESP_OK                 0
#define ESP_FAIL              -1
#define ESP_ERR_NO_MEM         0x101
#define ESP_ERR_INVALID_ARG    0x102
#define ESP_ERR_INVALID_STATE  0x103
#define ESP_ERR_INVALID_SIZE   0x104
#define ESP_ERR_NOT_FOUND      0x105
#define ESP_ERR_TIMEOUT        0x107
#define ESP_ERR_NVS_BASE       0x1100
#define ESP_ERR_NVS_NOT_FOUND  (ESP_ERR_NVS_BASE + 2)

static inline const char *esp_err_to_name(esp_err_t code) {
    switch (code) {
        case ESP_OK:                return "ESP_OK";
        case ESP_FAIL:              return "ESP_FAIL";
        case ESP_ERR_NVS_NOT_FOUND: return "ESP_ERR_NVS_NOT_FOUND";
        default:                    return "ESP_ERR";
    }
}

#endif
