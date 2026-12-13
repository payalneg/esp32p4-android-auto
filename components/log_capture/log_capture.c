#include "log_capture.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "sdkconfig.h"

/* Compact ring buffer in RTC_NOINIT_ATTR (LP SRAM on ESP32-P4, RTC slow RAM
 * on ESP32-S3). Survives PANIC, WDT, CPU_LOCKUP, and BROWNOUT resets while
 * using zero PSRAM. Size is budgeted against each chip's RTC RAM:
 *   ESP32-P4: 32 KB LP SRAM total → 12 KB log ring
 *   ESP32-S3:  8 KB RTC slow RAM  →  4 KB log ring */
#ifdef CONFIG_LOG_CAPTURE_SIZE_KB
#define LOG_CAPTURE_SIZE   ((size_t)CONFIG_LOG_CAPTURE_SIZE_KB * 1024u)
#elif CONFIG_IDF_TARGET_ESP32P4
#define LOG_CAPTURE_SIZE   (12u * 1024u)
#else
#define LOG_CAPTURE_SIZE   (4u * 1024u)
#endif

#define LOG_LINE_MAX       384
#define LOG_RTC_MAGIC      0x4C4F4732u  /* 'LOG2' */

typedef struct {
    uint32_t magic;
    uint32_t capacity;
    uint32_t head;           /* next write index [0..capacity-1] */
    uint32_t total_written;  /* monotonic bytes accepted in this boot */
    char     buf[LOG_CAPTURE_SIZE];
} log_rtc_ring_t;

static RTC_NOINIT_ATTR log_rtc_ring_t s_rtc;

static bool           s_initialized;
static portMUX_TYPE   s_lock = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_orig_vprintf;

/* Previous boot's log tail, snapshotted at log_capture_init() before resetting
 * s_rtc for the new boot. Freed once crash_report finishes with it. */
static char          *s_prev_buf;
static size_t         s_prev_len;

static int log_capture_vprintf(const char *fmt, va_list args)
{
    va_list args_for_orig, args_for_capture;
    va_copy(args_for_orig,    args);
    va_copy(args_for_capture, args);

    int n = s_orig_vprintf ? s_orig_vprintf(fmt, args_for_orig) : 0;
    va_end(args_for_orig);

    char line[LOG_LINE_MAX];
    int len = vsnprintf(line, sizeof(line), fmt, args_for_capture);
    va_end(args_for_capture);
    if (len <= 0) return n;
    if (len >= (int)sizeof(line)) len = sizeof(line) - 1;

    portENTER_CRITICAL(&s_lock);
    uint32_t head = s_rtc.head;
    for (int i = 0; i < len; i++) {
        s_rtc.buf[head] = line[i];
        head++;
        if (head >= LOG_CAPTURE_SIZE) head = 0;
    }
    s_rtc.head = head;
    s_rtc.total_written += (uint32_t)len;
    portEXIT_CRITICAL(&s_lock);

    return n;
}

static void snapshot_previous_boot(void)
{
    if (s_rtc.magic != LOG_RTC_MAGIC ||
        s_rtc.capacity != LOG_CAPTURE_SIZE ||
        s_rtc.head >= LOG_CAPTURE_SIZE ||
        s_rtc.total_written == 0) {
        return;
    }

    size_t avail = s_rtc.total_written < LOG_CAPTURE_SIZE
                       ? s_rtc.total_written
                       : LOG_CAPTURE_SIZE;
    char *copy = heap_caps_malloc(avail + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) copy = malloc(avail + 1);
    if (!copy) return;

    size_t start = (s_rtc.head + LOG_CAPTURE_SIZE - avail) % LOG_CAPTURE_SIZE;
    for (size_t i = 0; i < avail; i++) {
        char c = s_rtc.buf[(start + i) % LOG_CAPTURE_SIZE];
        copy[i] = (c == '\0') ? ' ' : c;
    }
    copy[avail] = '\0';

    s_prev_buf = copy;
    s_prev_len = avail;
}

esp_err_t log_capture_init(void)
{
    if (s_initialized) return ESP_OK;

    snapshot_previous_boot();

    portENTER_CRITICAL(&s_lock);
    s_rtc.magic         = LOG_RTC_MAGIC;
    s_rtc.capacity      = LOG_CAPTURE_SIZE;
    s_rtc.head          = 0;
    s_rtc.total_written = 0;
    portEXIT_CRITICAL(&s_lock);

    s_orig_vprintf = esp_log_set_vprintf(log_capture_vprintf);
    s_initialized = true;
    return ESP_OK;
}

const char *log_capture_prev_boot(size_t *out_len)
{
    if (out_len) *out_len = s_prev_len;
    return s_prev_buf;
}

void log_capture_free_prev_boot(void)
{
    if (s_prev_buf) {
        free(s_prev_buf);
        s_prev_buf = NULL;
    }
    s_prev_len = 0;
}

size_t log_capture_snapshot(char *out, size_t out_size)
{
    if (!s_initialized || !out || out_size == 0) return 0;
    if (out_size == 1) { out[0] = '\0'; return 0; }

    portENTER_CRITICAL(&s_lock);
    size_t head      = s_rtc.head;
    size_t available = s_rtc.total_written < LOG_CAPTURE_SIZE
                           ? s_rtc.total_written
                           : LOG_CAPTURE_SIZE;
    size_t want      = available < out_size - 1 ? available : out_size - 1;
    size_t start     = (head + LOG_CAPTURE_SIZE - want) % LOG_CAPTURE_SIZE;
    for (size_t i = 0; i < want; i++) {
        out[i] = s_rtc.buf[(start + i) % LOG_CAPTURE_SIZE];
    }
    portEXIT_CRITICAL(&s_lock);

    out[want] = '\0';
    return want;
}

size_t log_capture_total_bytes(void)
{
    portENTER_CRITICAL(&s_lock);
    size_t total = s_rtc.total_written;
    portEXIT_CRITICAL(&s_lock);
    return total;
}

size_t log_capture_read(size_t *cursor, char *out, size_t out_size,
                        size_t *dropped)
{
    if (dropped) *dropped = 0;
    if (!s_initialized || !cursor || !out || out_size < 2) return 0;

    portENTER_CRITICAL(&s_lock);
    const size_t total     = s_rtc.total_written;
    const size_t available = total < LOG_CAPTURE_SIZE ? total : LOG_CAPTURE_SIZE;
    const size_t oldest    = total - available;

    size_t from = *cursor;
    size_t lost = 0;
    if (from < oldest) {
        lost = oldest - from;
        from = oldest;
    } else if (from > total) {
        from = total;
    }

    size_t want = total - from;
    if (want > out_size - 1) want = out_size - 1;

    size_t idx = from % LOG_CAPTURE_SIZE;
    for (size_t i = 0; i < want; i++) {
        out[i] = s_rtc.buf[idx];
        idx++;
        if (idx >= LOG_CAPTURE_SIZE) idx = 0;
    }

    *cursor = from + want;
    portEXIT_CRITICAL(&s_lock);

    out[want] = '\0';
    if (dropped) *dropped = lost;
    return want;
}
