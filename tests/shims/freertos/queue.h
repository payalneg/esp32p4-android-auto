#ifndef TEST_SHIM_FREERTOS_QUEUE_H
#define TEST_SHIM_FREERTOS_QUEUE_H

#include "freertos/FreeRTOS.h"
#include <stddef.h>

typedef void *QueueHandle_t;

static inline QueueHandle_t xQueueCreate(UBaseType_t len, UBaseType_t sz) { (void)len; (void)sz; return NULL; }
static inline BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t t) { (void)q; (void)item; (void)t; return pdFALSE; }
static inline BaseType_t xQueueReceive(QueueHandle_t q, void *buf, TickType_t t) { (void)q; (void)buf; (void)t; return pdFALSE; }
static inline void vQueueDelete(QueueHandle_t q) { (void)q; }

#endif
