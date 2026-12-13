#pragma once

#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Captures recent ESP_LOGx output into a compact ring buffer in
 * RTC_NOINIT_ATTR (LP/RTC RAM) so the log tail survives panics, WDT resets,
 * brownouts, and CPU lockups without consuming PSRAM.
 *
 * Call once during early boot (start of app_main). If the previous boot left
 * a valid ring in RTC_NOINIT_ATTR, log_capture_init() snapshots it into a
 * temporary buffer accessible via log_capture_prev_boot() before resetting
 * the live ring for the current boot. Safe to call multiple times. */
esp_err_t log_capture_init(void);

/* Return the log tail captured during the PREVIOUS boot (NUL-terminated), or
 * NULL if none was present (e.g. cold power-on). Call
 * log_capture_free_prev_boot() once crash_report has saved or discarded it. */
const char *log_capture_prev_boot(size_t *out_len);
void        log_capture_free_prev_boot(void);

/* Copy the most recent bytes of the current boot's log into `out`,
 * NUL-terminated. Returns the number of bytes written (excluding the NUL).
 * Thread-safe. */
size_t   log_capture_snapshot(char *out, size_t out_size);

/* Total bytes of log captured in the current boot, before any wrap. */
size_t   log_capture_total_bytes(void);

/* Streaming read for live log clients (e.g. main/debug_wifi.c). */
size_t   log_capture_read(size_t *cursor, char *out, size_t out_size,
                          size_t *dropped);

#ifdef __cplusplus
}
#endif
