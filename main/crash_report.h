/* Persistent crash / abnormal-reboot reporter.
 *
 * Captures two complementary layers:
 *   1. RTC_NOINIT_ATTR panic record (populated from __wrap_esp_panic_handler)
 *      + previous-boot log tail from log_capture's RTC_NOINIT_ATTR ring.
 *      Works on EVERY board immediately after an OTA update, even without
 *      a coredump partition, and also captures BROWNOUT / CPU_LOCKUP / WDT
 *      resets where the panic handler never ran.
 *   2. Standard ESP-IDF ELF coredump from the 64 KB `coredump` partition
 *      (when present). Provides full multi-task stack traces for GDB /
 *      `idf.py coredump-info`.
 *
 * On the next boot (BEFORE display_init() and BEFORE boot_guard_recovery()
 * returns), crash_report_boot_check() writes a human-readable .txt report
 * (and, if present, copies the raw .elf coredump and erases the coredump
 * partition) into /vescfs/crashes/ with automatic rotation. The companion
 * Settings app discovers, downloads, shares, and deletes them via ble_files. */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define CRASH_REPORT_DIR "/vescfs/crashes"

/* Run early in app_main() after init_nvs() and boot_guard_load(), BEFORE
 * display_init() and BEFORE boot_guard_recovery() early-returns. */
void crash_report_boot_check(void);

/* Cached count of .txt crash reports currently stored in CRASH_REPORT_DIR.
 * Exposed in boot_guard_status JSON so the companion app sees unread crashes
 * without polling the filesystem. */
int  crash_report_count(void);

/* Rescan CRASH_REPORT_DIR and update crash_report_count() (e.g. after the
 * companion app deletes a report over ble_files). */
void crash_report_refresh_count(void);

#ifdef __cplusplus
}
#endif
