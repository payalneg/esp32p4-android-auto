#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

static inline esp_err_t esp_cache_get_alignment(uint32_t heap_caps, size_t *out_alignment)
{
    (void)heap_caps;
    if (out_alignment) *out_alignment = 64;
    return ESP_OK;
}
