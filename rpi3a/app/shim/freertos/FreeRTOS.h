#pragma once
/* POSIX FreeRTOS compatibility shim for Raspberry Pi 3A+ Linux port. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint32_t TickType_t;
typedef int      BaseType_t;
typedef unsigned UBaseType_t;

#define pdTRUE               1
#define pdFALSE              0
#define pdPASS               1
#define pdFAIL               0
#define portMAX_DELAY        ((TickType_t)0xFFFFFFFFU)
#define portTICK_PERIOD_MS   1U
#define pdMS_TO_TICKS(ms)    ((TickType_t)(ms))
#define configTICK_RATE_HZ   1000U
