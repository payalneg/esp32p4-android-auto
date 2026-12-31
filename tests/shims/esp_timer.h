#ifndef TEST_SHIM_ESP_TIMER_H
#define TEST_SHIM_ESP_TIMER_H

#include <stdint.h>
#include "test_esp_shim.h"

static inline int64_t esp_timer_get_time(void)
{
    return (int64_t)test_clock_get_ms() * 1000LL;
}

#endif
