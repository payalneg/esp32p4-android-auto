#pragma once
/* POSIX FreeRTOS compatibility shim for Raspberry Pi 3A+ Linux port. */

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint32_t TickType_t;
typedef int      BaseType_t;
typedef unsigned UBaseType_t;
typedef pthread_mutex_t portMUX_TYPE;

#define portMUX_INITIALIZER_UNLOCKED PTHREAD_MUTEX_INITIALIZER
#define portENTER_CRITICAL(mux)      pthread_mutex_lock(mux)
#define portEXIT_CRITICAL(mux)       pthread_mutex_unlock(mux)

#define pdTRUE               1
#define pdFALSE              0
#define pdPASS               1
#define pdFAIL               0
#define portMAX_DELAY        ((TickType_t)0xFFFFFFFFU)
#define portTICK_PERIOD_MS   1U
#define pdMS_TO_TICKS(ms)    ((TickType_t)(ms))
#define configTICK_RATE_HZ   1000U
