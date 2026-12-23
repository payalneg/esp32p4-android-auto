#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RPI_OTA_EXIT_RESTART 42

typedef void (*rpi_ota_ble_notify_cb_t)(const uint8_t *data, size_t len);

/* Confirm current boot is healthy (removes /vescfs/.ota_pending). Call ~5s after boot. */
void rpi_ota_confirm_boot(void);

/* True when an OTA update or rollback requested a clean restart (exit code 42). */
bool rpi_ota_restart_requested(void);

/* True if /usr/bin/vesc-display.prev exists for rollback. */
bool rpi_ota_has_previous(void);

/* Install a firmware buffer (plain AArch64 ELF or gzip-compressed AArch64 ELF).
 * If expected_sha256 != NULL (32 bytes), verifies SHA-256 of the raw received buffer.
 * On success, atomically replaces /usr/bin/vesc-display (saving .prev), writes
 * /vescfs/.ota_pending, and schedules a clean restart. Returns 0 on success or error code. */
int rpi_ota_install_buffer(const uint8_t *buf, size_t len,
                           const uint8_t *expected_sha256,
                           char *err_msg, size_t err_sz);

/* Swap /usr/bin/vesc-display.prev back to /usr/bin/vesc-display and schedule restart. */
int rpi_ota_rollback(char *err_msg, size_t err_sz);

/* BLE OTA wire protocol (compatible with main/ble_ota.c & flutter-application ble_ota.dart) */
void rpi_ota_set_ble_notify_cb(rpi_ota_ble_notify_cb_t cb);
void rpi_ota_ble_ctrl_write(const uint8_t *data, size_t len);
void rpi_ota_ble_data_write(const uint8_t *data, size_t len);
void rpi_ota_ble_on_disconnect(void);
