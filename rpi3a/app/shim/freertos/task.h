#pragma once
/* POSIX pthread-backed FreeRTOS task shim. */

#include "FreeRTOS.h"
#include "rpi_tick.h"

#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

typedef void (*TaskFunction_t)(void *);
typedef pthread_t TaskHandle_t;

typedef struct {
    TaskFunction_t fn;
    void          *arg;
} rpi_task_trampoline_t;

static inline void *rpi_task_entry(void *raw)
{
    rpi_task_trampoline_t t = *(rpi_task_trampoline_t *)raw;
    free(raw);
    t.fn(t.arg);
    return NULL;
}

static inline BaseType_t xTaskCreate(TaskFunction_t fn, const char *name,
                                     uint32_t stack_depth, void *param,
                                     UBaseType_t prio, TaskHandle_t *out_handle)
{
    (void)name;
    (void)stack_depth;
    (void)prio;
    rpi_task_trampoline_t *t = (rpi_task_trampoline_t *)malloc(sizeof(*t));
    if (!t) return pdFAIL;
    t->fn  = fn;
    t->arg = param;

    pthread_t tid;
    if (pthread_create(&tid, NULL, rpi_task_entry, t) != 0) {
        free(t);
        return pdFAIL;
    }
    if (out_handle) {
        *out_handle = tid;
    } else {
        pthread_detach(tid);
    }
    return pdPASS;
}

static inline BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name,
                                                 uint32_t stack_depth, void *param,
                                                 UBaseType_t prio, TaskHandle_t *out_handle,
                                                 BaseType_t core_id)
{
    (void)core_id;
    return xTaskCreate(fn, name, stack_depth, param, prio, out_handle);
}

static inline void vTaskDelete(TaskHandle_t handle)
{
    if (handle == 0) {
        pthread_exit(NULL);
    } else {
        pthread_cancel(handle);
    }
}

static inline void vTaskDelay(TickType_t ticks)
{
    if (ticks > 0) {
        usleep((useconds_t)ticks * 1000U);
    }
}

static inline TickType_t xTaskGetTickCount(void)
{
    return (TickType_t)rpi_tick_ms();
}
