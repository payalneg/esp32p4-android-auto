#pragma once
/* POSIX pthread_mutex-backed FreeRTOS semaphore/mutex shim. */

#include "FreeRTOS.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>

typedef pthread_mutex_t *SemaphoreHandle_t;

static inline SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    pthread_mutex_t *m = (pthread_mutex_t *)malloc(sizeof(*m));
    if (!m) return NULL;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(m, &attr);
    pthread_mutexattr_destroy(&attr);
    return m;
}

static inline SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    SemaphoreHandle_t s = xSemaphoreCreateMutex();
    if (s) pthread_mutex_lock(s);
    return s;
}

static inline BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks)
{
    if (!sem) return pdFALSE;
    if (ticks == portMAX_DELAY) {
        return pthread_mutex_lock(sem) == 0 ? pdTRUE : pdFALSE;
    }
    if (ticks == 0) {
        return pthread_mutex_trylock(sem) == 0 ? pdTRUE : pdFALSE;
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec  += ticks / 1000U;
    ts.tv_nsec += (long)(ticks % 1000U) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    return pthread_mutex_timedlock(sem, &ts) == 0 ? pdTRUE : pdFALSE;
}

static inline BaseType_t xSemaphoreGive(SemaphoreHandle_t sem)
{
    if (!sem) return pdFALSE;
    return pthread_mutex_unlock(sem) == 0 ? pdTRUE : pdFALSE;
}

static inline void vSemaphoreDelete(SemaphoreHandle_t sem)
{
    if (!sem) return;
    pthread_mutex_destroy(sem);
    free(sem);
}

#define xSemaphoreCreateRecursiveMutex()       xSemaphoreCreateMutex()
#define xSemaphoreTakeRecursive(sem, ticks)    xSemaphoreTake((sem), (ticks))
#define xSemaphoreGiveRecursive(sem)           xSemaphoreGive((sem))
