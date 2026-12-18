/*
    Copyright 2025 Super VESC Display
    Copyright 2026 Adapted to ESP-IDF for ESP32-P4 (GPL-3.0).
*/

#include "vesc_can/vesc_rt_data.h"

#include "vesc_can/buffer.h"
#include "vesc_can/comm_can.h"
#include "vesc_can/vesc_link.h"
#include "vesc_can/vesc_lisp_poll.h"
#include "vesc_can/vesc_io_data.h"
#include "vesc_can/vesc_lisp_panel.h"
#include "sdkconfig.h"

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <string.h>
#include <math.h>

static const char *TAG = "vesc_rt";

/* SETUP_VALUES selective request mask bits. */
#define MASK_TEMP_MOS           (1U << 0)
#define MASK_TEMP_MOTOR         (1U << 1)
#define MASK_CURRENT_MOTOR      (1U << 2)
#define MASK_CURRENT_IN         (1U << 3)
#define MASK_DUTY_NOW           (1U << 4)
#define MASK_RPM                (1U << 5)
#define MASK_SPEED              (1U << 6)
#define MASK_V_IN               (1U << 7)
#define MASK_BATTERY_LEVEL      (1U << 8)
#define MASK_AMP_HOURS          (1U << 9)
#define MASK_AMP_HOURS_CHARGED  (1U << 10)
#define MASK_WATT_HOURS         (1U << 11)
#define MASK_WATT_HOURS_CHARGED (1U << 12)
#define MASK_TACHOMETER         (1U << 13)
#define MASK_TACHOMETER_ABS     (1U << 14)
#define MASK_POSITION           (1U << 15)
#define MASK_FAULT_CODE         (1U << 16)
#define MASK_VESC_ID            (1U << 17)
#define MASK_NUM_VESCS          (1U << 18)
#define MASK_BATTERY_WH         (1U << 19)
#define MASK_ODOMETER           (1U << 20)
#define MASK_UPTIME_MS          (1U << 21)

#define RANGE_FIELDS (MASK_WATT_HOURS | MASK_WATT_HOURS_CHARGED | MASK_TACHOMETER_ABS | MASK_BATTERY_WH)
#define RT_FRESH_MS 5000U

static float s_direct_km = NAN;
static uint32_t s_direct_rx_ms;

static float direct_range_km(float left_wh, float used_wh, float regen_wh, float distance_m)
{
    /* VESC setup data contains remaining Wh, not remaining distance. Derive
     * the estimate solely from the controller's same-session counters. */
    if (!isfinite(left_wh) || left_wh < 0.0f ||
        !isfinite(used_wh) || used_wh < 0.0f ||
        !isfinite(regen_wh) || regen_wh < 0.0f ||
        !isfinite(distance_m) || distance_m < 100.0f || used_wh <= regen_wh) {
        return NAN;
    }
    return fminf(left_wh * (distance_m / 1000.0f) / (used_wh - regen_wh), 999.9f);
}

static vesc_setup_values_t s_rt_data;
static bool                s_data_received      = false;
static bool                s_active             = false;
static volatile bool       s_suspended          = false;
static uint8_t             s_target_vesc_id     = 10;
static uint32_t            s_request_interval_ms = 100;
static uint32_t            s_last_request_ms    = 0;
static TaskHandle_t        s_task_handle        = NULL;

static inline uint32_t millis_now(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void vesc_rt_data_init(uint8_t target_vesc_id, uint32_t poll_interval_ms)
{
    memset(&s_rt_data, 0, sizeof(s_rt_data));
    s_direct_km = NAN;
    s_direct_rx_ms = 0;
    s_data_received       = false;
    s_active              = false;
    s_target_vesc_id      = target_vesc_id;
    s_request_interval_ms = poll_interval_ms ? poll_interval_ms : 100;
    s_last_request_ms     = 0;
    ESP_LOGI(TAG, "init target=%u interval=%u ms", target_vesc_id,
             (unsigned)s_request_interval_ms);
}

void vesc_rt_data_start(void)
{
    s_active           = true;
    s_last_request_ms  = 0;
    ESP_LOGI(TAG, "polling started");
}

void vesc_rt_data_stop(void)
{
    s_active = false;
    ESP_LOGI(TAG, "polling stopped");
}

void vesc_rt_data_set_suspended(bool suspended)
{
    s_suspended = suspended;
}

void vesc_rt_data_request(void)
{
    uint32_t mask =
        MASK_AMP_HOURS |
        MASK_TEMP_MOS |
        MASK_TEMP_MOTOR |
        MASK_CURRENT_MOTOR |
        MASK_CURRENT_IN |
        MASK_DUTY_NOW |
        MASK_RPM |
        MASK_BATTERY_LEVEL |
        MASK_SPEED |
        MASK_V_IN |
        MASK_WATT_HOURS |
        MASK_WATT_HOURS_CHARGED |
        MASK_TACHOMETER_ABS |
        MASK_FAULT_CODE |
        MASK_BATTERY_WH |
        MASK_ODOMETER |
        MASK_UPTIME_MS;

    uint8_t  send_buffer[10];
    int32_t  ind = 0;
    send_buffer[ind++] = COMM_GET_VALUES_SETUP_SELECTIVE;
    buffer_append_uint32(send_buffer, mask, &ind);

    /* send=0: VESC will reply over CAN (PROCESS_*_BUFFER). Synced so this
     * reply can't interleave with the LISP-stats / IO-decode polls' replies
     * in the shared per-id reassembly buffer. Over BLE the reassembler is not
     * the reason — there the link itself carries one request at a time — but
     * the discipline and this call are the same. */
    vesc_link_send_sync(s_target_vesc_id, send_buffer, ind, 0,
                        vesc_link_sync_timeout_ms());
}

/* COMM_GET_VALUES (the classic MC dataset, cmd 4). Fixed layout, no mask and
 * no speed field — that one only exists in the setup values. Still worth
 * parsing: it is what VESC Tool's realtime screen may ask for, and while the
 * phone is polling, this device's own SETUP_SELECTIVE poll is throttled to
 * 1 Hz (vesc_link_poll_ms), so the phone's answers are what keeps the
 * dashboard current. */
static bool rt_parse_mc_values(const uint8_t *data, unsigned int len)
{
    int32_t ind = 1;
#define RT_HAVE(n) (((unsigned int)ind + (unsigned int)(n)) <= len)
    if (!RT_HAVE(2)) return false;
    s_rt_data.temp_mos = buffer_get_float16(data, 1e1f, &ind);
    if (!RT_HAVE(2)) return false;
    s_rt_data.temp_motor = buffer_get_float16(data, 1e1f, &ind);
    if (!RT_HAVE(4)) return false;
    s_rt_data.current_motor = buffer_get_float32(data, 1e2f, &ind);
    if (!RT_HAVE(4)) return false;
    s_rt_data.current_in = buffer_get_float32(data, 1e2f, &ind);
    if (!RT_HAVE(8)) return false;                 /* id + iq — not shown here */
    ind += 8;
    if (!RT_HAVE(2)) return false;
    s_rt_data.duty_now = buffer_get_float16(data, 1e3f, &ind);
    if (!RT_HAVE(4)) return false;
    s_rt_data.rpm = buffer_get_float32(data, 1e0f, &ind);
    if (!RT_HAVE(2)) return false;
    s_rt_data.v_in = buffer_get_float16(data, 1e1f, &ind);
    if (!RT_HAVE(16)) return false;                /* Ah, Ah charged, Wh, Wh charged */
    s_rt_data.amp_hours = buffer_get_float32(data, 1e4f, &ind);
    s_rt_data.amp_hours_charged = buffer_get_float32(data, 1e4f, &ind);
    s_rt_data.watt_hours = buffer_get_float32(data, 1e4f, &ind);
    s_rt_data.watt_hours_charged = buffer_get_float32(data, 1e4f, &ind);
    if (!RT_HAVE(8)) return false;
    s_rt_data.tachometer = buffer_get_float32(data, 1e3f, &ind);
    s_rt_data.tachometer_abs = buffer_get_float32(data, 1e3f, &ind);
    if (!RT_HAVE(1)) return false;
    s_rt_data.fault_code = data[ind++];
    if (!RT_HAVE(4)) return false;
    s_rt_data.position = buffer_get_float32(data, 1e6f, &ind);
    if (!RT_HAVE(1)) return false;
    s_rt_data.vesc_id = data[ind++];
    return true;
#undef RT_HAVE
}

void vesc_rt_data_process_response(const uint8_t *data, unsigned int len)
{
    if (len < 1) return;

    uint8_t cmd = data[0];
    if (cmd == COMM_GET_VALUES) {
        /* A truncated packet must not stamp the dashboard as fresh. */
        if (!rt_parse_mc_values(data, len)) return;
        s_rt_data.rx_time = millis_now();
        s_data_received   = true;
        return;
    }
    /* Both SELECTIVE polls use the same mask and the same field order, so a
     * reply to VESC Tool's realtime request feeds the dashboard exactly like
     * this device's own. */
    if (cmd != COMM_GET_VALUES_SETUP &&
        cmd != COMM_GET_VALUES_SETUP_SELECTIVE &&
        cmd != COMM_GET_VALUES_SELECTIVE) {
        return;
    }

    int32_t  ind  = 1;
    uint32_t range_fields = 0;
    uint32_t mask = 0xFFFFFFFFu;
    if (cmd != COMM_GET_VALUES_SETUP) {
        if (len < 5) {
            ESP_LOGW(TAG, "selective response too short (%u)", len);
            return;
        }
        mask = buffer_get_uint32(data, &ind);
    }

    if ((mask & MASK_TEMP_MOS) && ind + 2 <= (int)len)
        s_rt_data.temp_mos = buffer_get_float16(data, 1e1f, &ind);
    if ((mask & MASK_TEMP_MOTOR) && ind + 2 <= (int)len)
        s_rt_data.temp_motor = buffer_get_float16(data, 1e1f, &ind);
    if ((mask & MASK_CURRENT_MOTOR) && ind + 4 <= (int)len)
        s_rt_data.current_motor = buffer_get_float32(data, 1e2f, &ind);
    if ((mask & MASK_CURRENT_IN) && ind + 4 <= (int)len)
        s_rt_data.current_in = buffer_get_float32(data, 1e2f, &ind);
    if ((mask & MASK_DUTY_NOW) && ind + 2 <= (int)len)
        s_rt_data.duty_now = buffer_get_float16(data, 1e3f, &ind);
    if ((mask & MASK_RPM) && ind + 4 <= (int)len)
        s_rt_data.rpm = buffer_get_float32(data, 1e0f, &ind);
    if ((mask & MASK_SPEED) && ind + 4 <= (int)len)
        s_rt_data.speed = buffer_get_float32(data, 1e3f, &ind);
    if ((mask & MASK_V_IN) && ind + 2 <= (int)len)
        s_rt_data.v_in = buffer_get_float16(data, 1e1f, &ind);
    if ((mask & MASK_BATTERY_LEVEL) && ind + 2 <= (int)len)
        s_rt_data.battery_level = buffer_get_float16(data, 1e3f, &ind);
    if ((mask & MASK_AMP_HOURS) && ind + 4 <= (int)len)
        s_rt_data.amp_hours = buffer_get_float32(data, 1e4f, &ind);
    if ((mask & MASK_AMP_HOURS_CHARGED) && ind + 4 <= (int)len)
        s_rt_data.amp_hours_charged = buffer_get_float32(data, 1e4f, &ind);
    if ((mask & MASK_WATT_HOURS) && ind + 4 <= (int)len) {
        s_rt_data.watt_hours = buffer_get_float32(data, 1e4f, &ind);
        range_fields |= MASK_WATT_HOURS;
    }
    if ((mask & MASK_WATT_HOURS_CHARGED) && ind + 4 <= (int)len) {
        s_rt_data.watt_hours_charged = buffer_get_float32(data, 1e4f, &ind);
        range_fields |= MASK_WATT_HOURS_CHARGED;
    }
    if ((mask & MASK_TACHOMETER) && ind + 4 <= (int)len)
        s_rt_data.tachometer = buffer_get_float32(data, 1e3f, &ind);
    if ((mask & MASK_TACHOMETER_ABS) && ind + 4 <= (int)len) {
        s_rt_data.tachometer_abs = buffer_get_float32(data, 1e3f, &ind);
        range_fields |= MASK_TACHOMETER_ABS;
    }
    if ((mask & MASK_POSITION) && ind + 4 <= (int)len)
        s_rt_data.position = buffer_get_float32(data, 1e6f, &ind);
    if ((mask & MASK_FAULT_CODE) && ind + 1 <= (int)len)
        s_rt_data.fault_code = data[ind++];
    if ((mask & MASK_VESC_ID) && ind + 1 <= (int)len)
        s_rt_data.vesc_id = data[ind++];
    if ((mask & MASK_NUM_VESCS) && ind + 1 <= (int)len)
        s_rt_data.num_vescs = data[ind++];
    if ((mask & MASK_BATTERY_WH) && ind + 4 <= (int)len) {
        s_rt_data.battery_wh = buffer_get_float32(data, 1e3f, &ind);
        range_fields |= MASK_BATTERY_WH;
    }
    if ((mask & MASK_ODOMETER) && ind + 4 <= (int)len)
        s_rt_data.odometer = buffer_get_uint32(data, &ind);
    if ((mask & MASK_UPTIME_MS) && ind + 4 <= (int)len)
        s_rt_data.uptime_ms = buffer_get_uint32(data, &ind);

    s_rt_data.rx_time = millis_now();
    s_data_received   = true;

    if (cmd != COMM_GET_VALUES_SELECTIVE && range_fields == RANGE_FIELDS) {
        s_direct_km = direct_range_km(s_rt_data.battery_wh, s_rt_data.watt_hours,
                                     s_rt_data.watt_hours_charged, s_rt_data.tachometer_abs);
        s_direct_rx_ms = s_rt_data.rx_time;
    }

    static uint32_t log_counter = 0;
    if (++log_counter >= 20) {
        log_counter = 0;
        float speed_kmh   = s_rt_data.speed * 3.6f;
        float odometer_km = s_rt_data.odometer / 1000.0f;
        float power_w     = s_rt_data.current_in * s_rt_data.v_in;
        /* Live telemetry once every 20 polls (~2 s) — useful when
         * debugging the VESC link, just noisy in the default log. */
        ESP_LOGD(TAG, "v=%.1fV i=%.1fA P=%.0fW spd=%.1fkm/h odo=%.1fkm",
                 s_rt_data.v_in, s_rt_data.current_in, power_w,
                 speed_kmh, odometer_km);
    }
}

void vesc_rt_data_inject(const vesc_setup_values_t *src)
{
    if (!src) return;
    s_rt_data = *src;
    s_rt_data.rx_time = millis_now();
    s_direct_km = direct_range_km(src->battery_wh, src->watt_hours,
                                 src->watt_hours_charged, src->tachometer_abs);
    s_direct_rx_ms = s_rt_data.rx_time;
    s_data_received   = true;
}

const vesc_setup_values_t *vesc_rt_data_get_latest(void) { return &s_rt_data; }

bool vesc_rt_data_is_fresh(void)
{
    if (!s_data_received) return false;
    uint32_t age = millis_now() - s_rt_data.rx_time;
    return age < RT_FRESH_MS;
}

float vesc_rt_data_get_direct_range_km(void)
{
    return millis_now() - s_direct_rx_ms < RT_FRESH_MS ? s_direct_km : NAN;
}

float vesc_rt_data_get_speed_kmh(void)
{
    return s_rt_data.speed * 3.6f;
}

float vesc_rt_data_get_trip_km(void)
{
    return s_rt_data.tachometer_abs / 1000.0f;
}

float vesc_rt_data_get_odometer_km(void)
{
    return s_rt_data.odometer / 1000.0f;
}

float vesc_rt_data_get_efficiency_whkm(void)
{
    float wh_consumed = s_rt_data.watt_hours - s_rt_data.watt_hours_charged;
    float distance_km = s_rt_data.tachometer_abs / 1000.0f;
    if (distance_km < 0.01f) return 0.0f;
    return wh_consumed / distance_km;
}

float vesc_rt_data_get_amp_hours(void)    { return s_rt_data.amp_hours; }
uint32_t vesc_rt_data_get_uptime_ms(void) { return s_rt_data.uptime_ms; }

void vesc_rt_data_loop(void)
{
    if (!s_active || s_suspended) return;
    uint32_t now = millis_now();
    if (now - s_last_request_ms >= vesc_link_poll_ms(s_request_interval_ms)) {
        vesc_rt_data_request();
        s_last_request_ms = now;
    }
}

static vesc_rt_aux_loop_t s_aux_loops[VESC_RT_AUX_LOOPS];

void vesc_rt_data_register_aux_loop(vesc_rt_aux_loop_t fn)
{
    if (!fn) return;
    for (int i = 0; i < VESC_RT_AUX_LOOPS; i++) {
        if (s_aux_loops[i] == fn) return;          /* idempotent */
        if (!s_aux_loops[i]) { s_aux_loops[i] = fn; return; }
    }
    ESP_LOGW(TAG, "no free aux poll slot");
}

/* Single CAN-polling task: drives both RT data (~100 ms cycle) and the
 * optional LISP stats poll (~100 ms cycle). Each _loop() function has its
 * own internal interval gate, so calling both at 50 Hz here is fine — the
 * actual `comm_can_send_buffer()` cadence is owned by the loops, not us.
 * Keeping them on one task halves FreeRTOS overhead and serialises CAN
 * writes onto a single context (no contention on the TWAI driver). */
static void rt_task(void *arg)
{
    (void)arg;
    /* Stay off the bus for the first few seconds so the other node on it (the
     * C3 BLE helper) can complete its own exchange with the LISP script. It
     * only ever asks once per second and loses the race against our streaming
     * requests; when it loses, it reports "no data from vesc" and pedal assist
     * never commands current. This used to work only by accident — the boot
     * splash delayed our CAN bring-up — so the quiet window is explicit now.
     * See CONFIG_VESC_CAN_POLL_START_DELAY_MS. The whole race is a shared-bus
     * problem, so it does not exist on a point-to-point BLE link — there the
     * link-up gate below is what holds the pollers back. */
#if CONFIG_VESC_CAN_POLL_START_DELAY_MS > 0
    if (vesc_link_get_mode() == VESC_LINK_MODE_CAN) {
        vTaskDelay(pdMS_TO_TICKS(CONFIG_VESC_CAN_POLL_START_DELAY_MS));
    }
#endif
    for (;;) {
        if (s_suspended) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        /* Nothing to poll until the transport can carry a request. Without
         * this a down BLE link would burn its full reply timeout on every
         * poll in the body below, several times per 20 ms tick. On CAN the
         * driver is up by the time we get here, so this costs nothing. */
        if (!vesc_link_is_up()) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        vesc_rt_data_loop();
#if CONFIG_VESC_CAN_LISP_POLL_ENABLE
        /* COMM_LISP_GET_STATS — no longer feeds the dashboard (its 18-var cap
         * dropped cruise/profile); cruise + profile now come via the DASH packet
         * below. Kept behind its Kconfig for a future generic stats viewer, but
         * skipped here so it doesn't burn a serialised CAN slot for nothing. */
        (void)0;
#endif
        /* One-shot stats requests (web LISP editor's Stats tab). No-op unless
         * someone asked, so the bus stays quiet with the page closed. */
        vesc_lisp_poll_once_loop();
        vesc_io_data_loop();
        /* Dashboard cruise/profile stats over the panel's COMM_CUSTOM_APP_DATA
         * channel — replaces COMM_LISP_GET_STATS (capped at 18 vars). Always on. */
        vesc_lisp_panel_dash_loop();
        /* Quick-action panel polling lives on THIS task too (no-op unless the
         * drawer is open) so its multi-frame UI_DESC/STATE replies can't race
         * the polls above into the shared per-id CAN reassembly buffer. */
        vesc_lisp_panel_poll_loop();
        /* PAS setpoint forwarding + watchdog — on this same serialised CAN task.
         * Re-sends the pedal-assist current to the LISP arbiter at ~20 Hz and
         * sends 0 once if the setpoint goes stale (sensor dropped). */
        vesc_lisp_panel_pas_loop();
        /* Registered extras — today the second head's temperature poll, which
         * only has work to do on a BLE link (on CAN those temps arrive as
         * broadcasts). */
        for (int i = 0; i < VESC_RT_AUX_LOOPS; i++) {
            if (s_aux_loops[i]) s_aux_loops[i]();
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

esp_err_t vesc_rt_data_start_task(void)
{
    if (s_task_handle) return ESP_OK;
    BaseType_t r = xTaskCreatePinnedToCore(rt_task, "vesc_rt", 3072, NULL, 5, &s_task_handle, 0);
    return r == pdPASS ? ESP_OK : ESP_FAIL;
}
