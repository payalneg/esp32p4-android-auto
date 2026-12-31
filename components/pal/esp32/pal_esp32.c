#include "pal_err.h"
#include "pal_kv.h"
#include "pal_mem.h"
#include "pal_sync.h"
#include "pal_time.h"
#include "pal_ui.h"

#include "bsp/esp-bsp.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_private/esp_cache_private.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include <stdlib.h>

int64_t pal_time_us(void)
{
    return esp_timer_get_time();
}

void pal_sleep_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

struct pal_timer {
    esp_timer_handle_t h;
};

pal_timer_t pal_timer_create(const char *name, pal_timer_cb_t cb, void *arg)
{
    struct pal_timer *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    const esp_timer_create_args_t args = {
        .callback = cb,
        .arg = arg,
        .name = name ? name : "pal_timer",
    };
    if (esp_timer_create(&args, &t->h) != ESP_OK) {
        free(t);
        return NULL;
    }
    return t;
}

bool pal_timer_start_periodic(pal_timer_t t, uint64_t period_us)
{
    if (!t || !t->h) return false;
    return esp_timer_start_periodic(t->h, period_us) == ESP_OK;
}

void pal_timer_stop(pal_timer_t t)
{
    if (t && t->h) esp_timer_stop(t->h);
}

void pal_timer_destroy(pal_timer_t t)
{
    if (!t) return;
    if (t->h) {
        esp_timer_stop(t->h);
        esp_timer_delete(t->h);
    }
    free(t);
}

void *pal_malloc_ext(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

void *pal_calloc_ext(size_t n, size_t size)
{
    return heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

void *pal_aligned_calloc_dma(size_t alignment, size_t n, size_t size)
{
    return heap_caps_aligned_calloc(alignment, n, size,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
}

void pal_free(void *ptr)
{
    heap_caps_free(ptr);
}

size_t pal_free_ext_bytes(void)
{
    return heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
}

size_t pal_available_ram_bytes(void)
{
    return heap_caps_get_free_size(MALLOC_CAP_8BIT);
}

size_t pal_cache_line_size(void)
{
    size_t align = 64;
    if (esp_cache_get_alignment(MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA, &align) != ESP_OK ||
        align == 0) {
        align = 64;
    }
    return align;
}

void pal_cache_wb(void *ptr, size_t size)
{
    if (!ptr || size == 0) return;
    esp_cache_msync(ptr, size, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
}

struct pal_mutex {
    SemaphoreHandle_t h;
};

pal_mutex_t pal_mutex_create(void)
{
    struct pal_mutex *m = calloc(1, sizeof(*m));
    if (!m) return NULL;
    m->h = xSemaphoreCreateRecursiveMutex();
    if (!m->h) {
        free(m);
        return NULL;
    }
    return m;
}

void pal_mutex_destroy(pal_mutex_t m)
{
    if (!m) return;
    if (m->h) vSemaphoreDelete(m->h);
    free(m);
}

bool pal_mutex_lock(pal_mutex_t m)
{
    return m && m->h && xSemaphoreTakeRecursive(m->h, portMAX_DELAY) == pdTRUE;
}

bool pal_mutex_trylock(pal_mutex_t m)
{
    return m && m->h && xSemaphoreTakeRecursive(m->h, 0) == pdTRUE;
}

bool pal_mutex_lock_timeout(pal_mutex_t m, uint32_t timeout_ms)
{
    return m && m->h &&
           xSemaphoreTakeRecursive(m->h, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void pal_mutex_unlock(pal_mutex_t m)
{
    if (m && m->h) xSemaphoreGiveRecursive(m->h);
}

bool pal_kv_get_u8(const char *ns, const char *key, uint8_t *out_val)
{
    if (!ns || !key || !out_val) return false;
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = (nvs_get_u8(h, key, out_val) == ESP_OK);
    nvs_close(h);
    return ok;
}

bool pal_kv_set_u8(const char *ns, const char *key, uint8_t val)
{
    if (!ns || !key) return false;
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = (nvs_set_u8(h, key, val) == ESP_OK) && (nvs_commit(h) == ESP_OK);
    nvs_close(h);
    return ok;
}

bool pal_ui_lock(uint32_t timeout_ms)
{
    return bsp_display_lock(timeout_ms) == ESP_OK;
}

void pal_ui_unlock(void)
{
    bsp_display_unlock();
}

const char *pal_storage_root(void)
{
    return BSP_SD_MOUNT_POINT;
}

pal_err_t pal_storage_mount(void)
{
    esp_err_t e = bsp_sdcard_mount();
    if (e == ESP_OK || e == ESP_ERR_INVALID_STATE) return PAL_OK;
    return (pal_err_t)e;
}
