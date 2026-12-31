#define _DEFAULT_SOURCE
#include "pal_err.h"
#include "pal_kv.h"
#include "pal_mem.h"
#include "pal_sync.h"
#include "pal_time.h"
#include "pal_ui.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef PAL_LINUX_STORAGE_ROOT
#define PAL_LINUX_STORAGE_ROOT "/vescfs"
#endif

int64_t pal_time_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + (int64_t)(ts.tv_nsec / 1000L);
}

void pal_sleep_ms(uint32_t ms)
{
    usleep((useconds_t)ms * 1000U);
}

struct pal_timer {
    pal_timer_cb_t cb;
    void          *arg;
    uint64_t       period_us;
    volatile bool  running;
    pthread_t      tid;
};

static void *pal_timer_thread(void *raw)
{
    struct pal_timer *t = (struct pal_timer *)raw;
    while (t->running) {
        uint64_t rem = t->period_us;
        while (t->running && rem > 0) {
            uint64_t step = rem > 50000ULL ? 50000ULL : rem;
            usleep((useconds_t)step);
            rem -= step;
        }
        if (t->running && t->cb) {
            t->cb(t->arg);
        }
    }
    return NULL;
}

pal_timer_t pal_timer_create(const char *name, pal_timer_cb_t cb, void *arg)
{
    (void)name;
    struct pal_timer *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->cb = cb;
    t->arg = arg;
    return t;
}

bool pal_timer_start_periodic(pal_timer_t t, uint64_t period_us)
{
    if (!t || period_us == 0) return false;
    if (t->running) return true;
    t->period_us = period_us;
    t->running = true;
    if (pthread_create(&t->tid, NULL, pal_timer_thread, t) != 0) {
        t->running = false;
        return false;
    }
    return true;
}

void pal_timer_stop(pal_timer_t t)
{
    if (!t || !t->running) return;
    t->running = false;
    pthread_join(t->tid, NULL);
}

void pal_timer_destroy(pal_timer_t t)
{
    if (!t) return;
    pal_timer_stop(t);
    free(t);
}

void *pal_malloc_ext(size_t size)
{
    return malloc(size);
}

void *pal_calloc_ext(size_t n, size_t size)
{
    return calloc(n, size);
}

void *pal_aligned_calloc_dma(size_t alignment, size_t n, size_t size)
{
    if (alignment < sizeof(void *)) alignment = sizeof(void *);
    size_t total = n * size;
    void *ptr = NULL;
    if (posix_memalign(&ptr, alignment, total ? total : alignment) != 0) {
        return NULL;
    }
    memset(ptr, 0, total);
    return ptr;
}

void pal_free(void *ptr)
{
    free(ptr);
}

size_t pal_free_ext_bytes(void)
{
    /* RPi 3A+ has 512 MB unified RAM; report a generous headroom budget. */
    return 128U * 1024U * 1024U;
}

size_t pal_available_ram_bytes(void)
{
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return SIZE_MAX;
    char line[128];
    unsigned long kb;
    size_t result = SIZE_MAX;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "MemAvailable: %lu kB", &kb) == 1) {
            if (kb <= SIZE_MAX / 1024u) result = (size_t)kb * 1024u;
            break;
        }
    }
    fclose(f);
    return result;
}

size_t pal_cache_line_size(void)
{
    return 64;
}

void pal_cache_wb(void *ptr, size_t size)
{
    (void)ptr;
    (void)size;
}

struct pal_mutex {
    pthread_mutex_t m;
};

pal_mutex_t pal_mutex_create(void)
{
    struct pal_mutex *pm = calloc(1, sizeof(*pm));
    if (!pm) return NULL;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&pm->m, &attr);
    pthread_mutexattr_destroy(&attr);
    return pm;
}

void pal_mutex_destroy(pal_mutex_t pm)
{
    if (!pm) return;
    pthread_mutex_destroy(&pm->m);
    free(pm);
}

bool pal_mutex_lock(pal_mutex_t pm)
{
    return pm && pthread_mutex_lock(&pm->m) == 0;
}

bool pal_mutex_trylock(pal_mutex_t pm)
{
    return pm && pthread_mutex_trylock(&pm->m) == 0;
}

bool pal_mutex_lock_timeout(pal_mutex_t pm, uint32_t timeout_ms)
{
    if (!pm) return false;
    if (timeout_ms == 0) return pthread_mutex_trylock(&pm->m) == 0;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)(timeout_ms / 1000U);
    ts.tv_nsec += (long)(timeout_ms % 1000U) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    return pthread_mutex_timedlock(&pm->m, &ts) == 0;
}

void pal_mutex_unlock(pal_mutex_t pm)
{
    if (pm) pthread_mutex_unlock(&pm->m);
}

static void kv_path(char *out, size_t cap, const char *ns, const char *key)
{
    snprintf(out, cap, "%s/.kv_%s_%s", PAL_LINUX_STORAGE_ROOT, ns, key);
}

bool pal_kv_get_u8(const char *ns, const char *key, uint8_t *out_val)
{
    if (!ns || !key || !out_val) return false;
    char p[128];
    kv_path(p, sizeof(p), ns, key);
    FILE *f = fopen(p, "r");
    if (!f) return false;
    unsigned v = 0;
    bool ok = (fscanf(f, "%u", &v) == 1 && v <= 255U);
    fclose(f);
    if (ok) *out_val = (uint8_t)v;
    return ok;
}

bool pal_kv_set_u8(const char *ns, const char *key, uint8_t val)
{
    if (!ns || !key) return false;
    mkdir(PAL_LINUX_STORAGE_ROOT, 0755);
    char p[128];
    kv_path(p, sizeof(p), ns, key);
    FILE *f = fopen(p, "w");
    if (!f) return false;
    fprintf(f, "%u\n", (unsigned)val);
    fclose(f);
    return true;
}

bool pal_ui_lock(uint32_t timeout_ms)
{
    (void)timeout_ms;
    return true;
}

void pal_ui_unlock(void)
{
}

const char *pal_storage_root(void)
{
    return PAL_LINUX_STORAGE_ROOT;
}

pal_err_t pal_storage_mount(void)
{
    mkdir(PAL_LINUX_STORAGE_ROOT, 0755);
    return PAL_OK;
}
