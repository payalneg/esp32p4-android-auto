/*
    Copyright 2026 ESP32-P4 Android Auto / VESC Display (GPL-3.0).

    See can_scan.h. Lives in vesc_can so both the UI and future callers can
    reach it; comm_can owns the TWAI driver and the scan probes.
*/

#include "vesc_can/can_scan.h"

#include "vesc_can/comm_can.h"
#include "vesc_can/vesc_link.h"
#include "vesc_can/vesc_rt_data.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#include <string.h>

static const char *TAG = "can_scan";

#define SCAN_PING_TIMEOUT_MS  25   /* ≥ two 100 Hz ticks — see comm_can's scan_ms_to_ticks */
#define SCAN_FW_TIMEOUT_MS    150
#define SCAN_ACK_ERROR_LIMIT  3

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static can_scan_status_t s_status;
static volatile bool s_running;
static volatile bool s_stop;
static uint16_t s_restore_kbps = 500;
static TaskHandle_t s_task;

static const char *hw_type_label(uint8_t hw_type)
{
    switch ((HW_TYPE)hw_type) {
    case HW_TYPE_VESC:          return "VESC";
    case HW_TYPE_VESC_BMS:      return "VESC BMS";
    case HW_TYPE_CUSTOM_MODULE: return "Custom module";
    default:                    return "CAN device";
    }
}

static void set_progress(uint16_t kbps, uint16_t progress)
{
    portENTER_CRITICAL(&s_mux);
    s_status.speed_kbps = kbps;
    s_status.progress    = progress;
    portEXIT_CRITICAL(&s_mux);
}

static void copy_name(char *dst, size_t dst_sz, const char *src)
{
    if (!dst || dst_sz == 0) return;
    size_t i = 0;
    if (src) {
        while (i + 1 < dst_sz && src[i]) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void add_device(uint8_t id, uint16_t kbps, uint8_t hw_type)
{
    const char *fallback = hw_type_label(hw_type);

    portENTER_CRITICAL(&s_mux);
    int idx = -1;
    for (int i = 0; i < s_status.devices; i++) {
        if (s_status.dev[i].id == id && s_status.dev[i].kbps == kbps) {
            idx = i;
            break;
        }
    }
    if (idx < 0 && s_status.devices < CAN_SCAN_MAX_DEVICES) {
        idx = s_status.devices++;
        memset(&s_status.dev[idx], 0, sizeof(s_status.dev[idx]));
        s_status.dev[idx].id   = id;
        s_status.dev[idx].kbps = kbps;
    }
    if (idx >= 0) {
        can_scan_device_t *d = &s_status.dev[idx];
        d->id       = id;
        d->kbps     = kbps;
        d->hw_type  = hw_type;
        d->has_fw   = false;
        d->fw_major = 0;
        d->fw_minor = 0;
        copy_name(d->name, sizeof(d->name), fallback);
    }
    portEXIT_CRITICAL(&s_mux);
}

static void update_device_fw(uint8_t id, uint16_t kbps, uint8_t major,
                             uint8_t minor, const char *name)
{
    portENTER_CRITICAL(&s_mux);
    for (int i = 0; i < s_status.devices; i++) {
        can_scan_device_t *d = &s_status.dev[i];
        if (d->id != id || d->kbps != kbps) continue;
        d->has_fw   = true;
        d->fw_major = major;
        d->fw_minor = minor;
        if (name && name[0]) {
            copy_name(d->name, sizeof(d->name), name);
        }
        break;
    }
    portEXIT_CRITICAL(&s_mux);
}

static void can_scan_task(void *arg)
{
    (void)arg;
    const uint16_t restore = s_restore_kbps;
    const uint8_t  local_id = comm_can_get_local_id();

    ESP_LOGI(TAG, "scan start: own id %u, restore %u kbps", local_id, restore);

    /* Bus ownership. Let a poll that was already in flight finish before the
     * first driver teardown; the poll task then stays off the bus until the
     * scan is done and the original speed is back. */
    vesc_rt_data_set_suspended(true);
    vTaskDelay(pdMS_TO_TICKS(120));

    static const uint16_t std_speeds[4] = { 125, 250, 500, 1000 };
    uint16_t order[4];
    int n = 0;
    order[n++] = restore;
    for (int i = 0; i < 4; i++) {
        if (std_speeds[i] != restore) order[n++] = std_speeds[i];
    }

    for (int si = 0; si < n && !s_stop; si++) {
        uint16_t kbps = order[si];
        ESP_LOGI(TAG, "sweeping %u kbps", kbps);
        set_progress(kbps, 0);

        if (comm_can_reinit(local_id, kbps) != ESP_OK) {
            ESP_LOGW(TAG, "reinit %u kbps failed — skipping", kbps);
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(20));

        uint32_t last_bus_err = 0;
        comm_can_get_bus_health(&last_bus_err, NULL);
        int ack_errors = 0;

        for (int id = 1; id <= 254 && !s_stop; id++) {
            if (id == local_id) continue;
            set_progress(kbps, (uint16_t)id);

            uint8_t responder = 0;
            HW_TYPE hw_type = HW_TYPE_VESC;
            if (comm_can_scan_ping((uint8_t)id, &responder, &hw_type,
                                   SCAN_PING_TIMEOUT_MS)) {
                ack_errors = 0;
                comm_can_get_bus_health(&last_bus_err, NULL);
                uint8_t dev_id = (responder >= 1 && responder <= 254)
                                     ? responder : (uint8_t)id;
                if (dev_id == local_id) continue;
                ESP_LOGI(TAG, "found node %u (hw_type %d) at %u kbps",
                         dev_id, (int)hw_type, kbps);
                add_device(dev_id, kbps, (uint8_t)hw_type);

                if (s_stop) break;
                uint8_t maj = 0, min = 0;
                char name[CAN_SCAN_NAME_LEN];
                name[0] = '\0';
                if (comm_can_scan_fw(dev_id, SCAN_FW_TIMEOUT_MS,
                                     &maj, &min, name, sizeof(name))) {
                    ESP_LOGI(TAG, "id %u: \"%s\" %u.%02u",
                             dev_id, name, maj, min);
                    update_device_fw(dev_id, kbps, maj, min, name);
                }
            } else {
                /* A live bus segment at this bitrate ACKs every frame at the
                 * physical layer, even when the pinged id does not exist. No
                 * ACK therefore means nobody is listening at this speed; a
                 * couple of errors are enough to skip it instead of filling
                 * the bus with error frames for 253 ids. */
                uint32_t bus_err = 0;
                comm_can_get_bus_health(&bus_err, NULL);
                if (bus_err != last_bus_err) {
                    last_bus_err = bus_err;
                    if (++ack_errors >= SCAN_ACK_ERROR_LIMIT) {
                        ESP_LOGI(TAG, "no ACK at %u kbps — moving on", kbps);
                        break;
                    }
                } else {
                    ack_errors = 0;
                }
            }
        }
    }

    /* Always restore the configured bus speed and release the poll task. */
    if (comm_can_reinit(local_id, restore) != ESP_OK) {
        ESP_LOGW(TAG, "restore to %u kbps failed", restore);
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    vesc_rt_data_set_suspended(false);

    bool cancelled = s_stop;
    uint8_t found;
    portENTER_CRITICAL(&s_mux);
    s_status.running   = false;
    s_status.done      = true;
    s_status.cancelled = cancelled;
    s_status.progress  = s_status.total_ids;
    found = s_status.devices;
    portEXIT_CRITICAL(&s_mux);
    s_running = false;
    s_task = NULL;
    ESP_LOGI(TAG, "scan %s: %u device(s)",
             cancelled ? "cancelled" : "done", (unsigned)found);
    vTaskDelete(NULL);
}

bool can_scan_start(uint16_t restore_kbps)
{
    if (s_running) return false;
    if (vesc_link_get_mode() != VESC_LINK_MODE_CAN) return false;
    if (!comm_can_is_running()) return false;

    if (restore_kbps != 125 && restore_kbps != 250 &&
        restore_kbps != 500 && restore_kbps != 1000) {
        restore_kbps = 500;
    }

    portENTER_CRITICAL(&s_mux);
    if (s_status.running) {
        portEXIT_CRITICAL(&s_mux);
        return false;
    }
    memset(&s_status, 0, sizeof(s_status));
    s_status.running   = true;
    s_status.total_ids = 254;
    s_status.speed_kbps = restore_kbps;
    portEXIT_CRITICAL(&s_mux);

    s_restore_kbps = restore_kbps;
    s_stop = false;
    s_running = true;

    BaseType_t ok = xTaskCreatePinnedToCore(can_scan_task, "can_scan",
                                            4096, NULL, 5, &s_task, 0);
    if (ok != pdPASS) {
        ESP_LOGW(TAG, "no internal RAM for can_scan stack — trying PSRAM");
        ok = xTaskCreatePinnedToCoreWithCaps(can_scan_task, "can_scan",
                                             4096, NULL, 5, &s_task, 0,
                                             MALLOC_CAP_SPIRAM);
    }
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "could not create can_scan task");
        s_running = false;
        portENTER_CRITICAL(&s_mux);
        s_status.running = false;
        portEXIT_CRITICAL(&s_mux);
        return false;
    }
    return true;
}

void can_scan_stop(void)
{
    s_stop = true;
}

void can_scan_stop_wait(void)
{
    if (!s_running) return;
    s_stop = true;
    uint32_t t0 = (uint32_t)(esp_timer_get_time() / 1000);
    while (s_running &&
           (uint32_t)(esp_timer_get_time() / 1000 - t0) < 3000) {
        vTaskDelay(1);   /* one tick; pdMS_TO_TICKS(5) is 0 at 100 Hz */
    }
}

bool can_scan_is_running(void)
{
    return s_running;
}

void can_scan_get_status(can_scan_status_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_mux);
    *out = s_status;
    portEXIT_CRITICAL(&s_mux);
}
