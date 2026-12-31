#ifndef TEST_ESP_SHIM_H
#define TEST_ESP_SHIM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Controllable monotonic clock shared by esp_timer_get_time(), rpi_tick_ms(), and lv_tick_get(). */
void     test_clock_set_ms(uint32_t ms);
void     test_clock_advance_ms(uint32_t delta_ms);
uint32_t test_clock_get_ms(void);

/* In-memory NVS reset (clears all namespaces/keys between tests). */
void     test_nvs_reset(void);

#endif /* TEST_ESP_SHIM_H */
