#pragma once
/* RPi 3A+ Linux shim for ESP-IDF esp_timer.h (monotonic clock + periodic pthread timers). */
#include "esp_err.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static inline int64_t esp_timer_get_time(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + (int64_t)(ts.tv_nsec / 1000L);
}

typedef void (*esp_timer_cb_t)(void *arg);

typedef struct {
    esp_timer_cb_t callback;
    void          *arg;
    const char    *name;
} esp_timer_create_args_t;

typedef struct rpi_esp_timer {
    esp_timer_cb_t cb;
    void          *arg;
    uint64_t       period_us;
    volatile bool  running;
    pthread_t      tid;
} *esp_timer_handle_t;

static inline void *rpi_esp_timer_thread(void *raw)
{
    esp_timer_handle_t t = (esp_timer_handle_t)raw;
    while (t->running) {
        usleep((useconds_t)(t->period_us > 1000000ULL ? 1000000ULL : t->period_us));
        if (t->running && t->cb) {
            t->cb(t->arg);
        }
    }
    return NULL;
}

static inline esp_err_t esp_timer_create(const esp_timer_create_args_t *args,
                                         esp_timer_handle_t *out)
{
    if (!args || !out) return ESP_ERR_INVALID_ARG;
    esp_timer_handle_t t = (esp_timer_handle_t)calloc(1, sizeof(*t));
    if (!t) return ESP_ERR_NO_MEM;
    t->cb  = args->callback;
    t->arg = args->arg;
    *out = t;
    return ESP_OK;
}

static inline esp_err_t esp_timer_start_periodic(esp_timer_handle_t t, uint64_t period_us)
{
    if (!t || period_us == 0) return ESP_ERR_INVALID_ARG;
    if (t->running) return ESP_OK;
    t->period_us = period_us;
    t->running = true;
    if (pthread_create(&t->tid, NULL, rpi_esp_timer_thread, t) != 0) {
        t->running = false;
        return ESP_FAIL;
    }
    return ESP_OK;
}

static inline esp_err_t esp_timer_stop(esp_timer_handle_t t)
{
    if (!t || !t->running) return ESP_OK;
    t->running = false;
    pthread_join(t->tid, NULL);
    return ESP_OK;
}
