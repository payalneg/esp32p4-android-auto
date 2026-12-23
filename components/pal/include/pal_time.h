#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Monotonic time in microseconds since boot. */
int64_t pal_time_us(void);

/* Sleep current thread/task for at least `ms` milliseconds. */
void pal_sleep_ms(uint32_t ms);

/* Periodic background timer (esp_timer on ESP32, pthread on Linux). */
typedef struct pal_timer *pal_timer_t;
typedef void (*pal_timer_cb_t)(void *arg);

pal_timer_t pal_timer_create(const char *name, pal_timer_cb_t cb, void *arg);
bool        pal_timer_start_periodic(pal_timer_t t, uint64_t period_us);
void        pal_timer_stop(pal_timer_t t);
void        pal_timer_destroy(pal_timer_t t);

#ifdef __cplusplus
}
#endif
