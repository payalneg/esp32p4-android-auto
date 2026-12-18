/*
    Copyright 2022 Benjamin Vedder benjamin@vedder.se
    Adapted from VESC firmware (GPL-3.0). Ported to ESP-IDF C.
*/

#include "vesc_can/comm_can.h"

#include "vesc_can/buffer.h"
#include "vesc_can/crc.h"
#include "vesc_can/vesc_link.h"

#include "driver/twai.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"   /* xTaskCreatePinnedToCoreWithCaps */
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdbool.h>
#include <string.h>

static const char *TAG = "vesc_can";

#define RX_BUFFER_NUM   3
/* Match PACKET_PARSER_MAX_PAYLOAD — VESC Tool's SET_MCCONF over BLE
 * arrives as PROCESS_RX_BUFFER fragments and we reassemble here before
 * handing to the packet handler. 512 was the historical FW value; recent
 * VESC FW emits configs up to ~800 B. */
#define RX_BUFFER_SIZE  1024
#define RXBUF_LEN       50

static can_status_msg   stat_msgs  [CAN_STATUS_MSGS_TO_STORE];
static can_status_msg_2 stat_msgs_2[CAN_STATUS_MSGS_TO_STORE];
static can_status_msg_3 stat_msgs_3[CAN_STATUS_MSGS_TO_STORE];
static can_status_msg_4 stat_msgs_4[CAN_STATUS_MSGS_TO_STORE];
static can_status_msg_5 stat_msgs_5[CAN_STATUS_MSGS_TO_STORE];
static can_status_msg_6 stat_msgs_6[CAN_STATUS_MSGS_TO_STORE];

static twai_timing_config_t        s_t_config = TWAI_TIMING_CONFIG_500KBITS();
static const twai_filter_config_t  s_f_config = TWAI_FILTER_CONFIG_ACCEPT_ALL();
static twai_general_config_t       s_g_config = TWAI_GENERAL_CONFIG_DEFAULT(GPIO_NUM_NC, GPIO_NUM_NC, TWAI_MODE_NORMAL);

static volatile bool s_init_done     = false;
static volatile bool s_sem_init_done = false;
static volatile bool s_stop_rx       = false;
static volatile bool s_rx_running    = false;
static volatile uint32_t s_recoveries; /* completed bus-off recoveries, see can_health_check */

/* Raw frame log for the CAN debug screen (see comm_can_log_read). Written
 * from rx_task and from any caller of comm_can_transmit_eid, so the ring is
 * guarded by a spinlock; reads copy out under the same lock. */
static portMUX_TYPE s_log_mux = portMUX_INITIALIZER_UNLOCKED;
static can_frame_t  s_frame_log[CAN_FRAME_LOG_SIZE];
static uint32_t     s_frame_log_head;
static uint32_t     s_frame_log_count;
static uint32_t     s_rx_frames;
static uint32_t     s_tx_frames;

static void log_frame(bool tx, uint32_t id, bool extd, bool rtr,
                      const uint8_t *data, uint8_t dlc);
static bool transmit_eid_internal(uint32_t id, const uint8_t *data,
                                  uint8_t len, bool single_shot);

static SemaphoreHandle_t s_ping_sem;
static SemaphoreHandle_t s_send_mutex;
/* Completion signal for reply-expecting polls. The VESC streams its reply back
 * as a FILL_RX_BUFFER…PROCESS_RX_BUFFER sequence that we reassemble into a
 * per-sender slot keyed only by CAN id; two such replies in flight from the
 * same node clobber each other's slot → CRC mismatch and a dropped packet.
 * The continuous polls avoid that by living on a single task (vesc_rt_data's
 * rt_task) which sends one request, waits on this semaphore until the reply is
 * reassembled and delivered, then fires the next. So this is a "reply arrived"
 * signal, not a mutex. (See comm_can_send_buffer_sync.) */
static SemaphoreHandle_t s_rx_done_sem;
/* The one-request-in-flight rail. The poll task serialises itself through
 * s_rx_done_sem alone, but the phone bridge sends from the NimBLE host task,
 * so without this a bridge request could be in flight at the same time as a
 * poll — two multi-frame replies from the same node into one reassembly slot.
 * Both comm_can_send_buffer_sync() and comm_can_send_buffer_from_phone() hold
 * it for the whole send→reply cycle. */
static SemaphoreHandle_t s_req_mutex;

/* Answer to the request comm_can_send_buffer_from_phone() put on the wire.
 * Armed at send time, claimed by decode_msg when a payload with the expected
 * command byte is delivered, and dropped by age so a request that was never
 * answered cannot claim some later reply.
 *
 * The match is a prefix, not just the command byte. For the two SELECTIVE
 * polls the firmware echoes the request's mask at the front of the reply, and
 * the mask is what tells the phone's dataset from this device's own: the
 * dashboard's SETUP_SELECTIVE poll and (on a BLE link) the second head's
 * temperature-only SELECTIVE poll carry the same command byte as VESC Tool's
 * realtime poll. Matching only the byte let one of those replies claim the
 * tag — the phone received a partial dataset and its own answer was dropped
 * (the once-a-second collapse to zero this bridge exists to prevent). */
/* What the answer to a bridge request must start with — see
 * vesc_link_reply_prefix(). Kept next to the tag so the send path and the
 * match path cannot drift apart. */
#define BRIDGE_REPLY_WINDOW_MS 2000u
#define BRIDGE_PREFIX_MAX VESC_LINK_REPLY_PREFIX_MAX
static volatile bool     s_bridge_pending;
static volatile uint8_t  s_bridge_prefix[BRIDGE_PREFIX_MAX];
static volatile uint8_t  s_bridge_prefix_len;
static volatile uint32_t s_bridge_sent_ms;
/* Armed by the bridge task (often the NimBLE host task's helper), claimed by
 * the CAN decode task — the prefix and the flag must change together. */
static portMUX_TYPE      s_bridge_mux = portMUX_INITIALIZER_UNLOCKED;
/* Set by decode_msg around the handler call, read by
 * comm_can_take_reply_from_bridge() from inside it. */
static volatile bool     s_delivering_bridge_reply;
static volatile HW_TYPE  s_ping_hw_last = HW_TYPE_VESC;
static volatile uint8_t  s_pong_id;

/* Exact-match COMM_FW_VERSION capture for comm_can_scan_fw(). The scan task
 * arms the target id and waits on s_scan_fw_sem; deliver_payload() consumes a
 * reply beginning with COMM_FW_VERSION from that sender so it never reaches
 * the normal packet handler (which would treat it as an unsolicited reply). */
static SemaphoreHandle_t s_scan_fw_sem;
static volatile bool     s_scan_fw_waiting;
static volatile bool     s_scan_fw_ok;
static volatile uint8_t  s_scan_fw_target;
static volatile uint8_t  s_scan_fw_major;
static volatile uint8_t  s_scan_fw_minor;
static char              s_scan_fw_name[32];

/* Identity served to a COMM_FW_VERSION request from the bus (VESC Tool's CAN
 * scan). Defaults keep the answer sane even if the app never calls
 * comm_can_set_fw_info(). */
static char    s_fw_hw_name[32] = "Super VESC Display";
static uint8_t s_fw_major       = 0;
static uint8_t s_fw_minor       = 0;
static uint8_t s_fw_uuid[12];

static uint8_t          s_rx_buffer[RX_BUFFER_NUM][RX_BUFFER_SIZE];
static int              s_rx_buffer_device_id[RX_BUFFER_NUM];
static volatile uint8_t s_rx_buffer_last_id;
static volatile uint8_t s_rx_buffer_response_type = 1;

static twai_message_t   s_rx_buf[RXBUF_LEN];
static volatile int     s_rx_write = 0;
static volatile int     s_rx_read  = 0;
/* rx_task pokes this so process_task starts decoding the moment a frame lands
 * instead of on the next tick. With FREERTOS_HZ=100 the old fixed
 * vTaskDelay(10 ms) added 0-10 ms to EVERY reassembled reply — a flat ~15%
 * tax on the request/reply round-trips that BLE↔CAN bridging is made of. */
static TaskHandle_t     s_process_task;

typedef struct {
    uint8_t controller_id;
    int     can_baud_rate_kbps;
} can_config_t;

static can_config_t s_can_config;

static can_packet_handler_t s_packet_handler = NULL;

static void decode_msg(uint32_t eid, uint8_t *data8, int len);
static void process_task(void *arg);
static void rx_task(void *arg);

static bool set_timing_for_speed(int can_speed_kbps)
{
    switch (can_speed_kbps) {
    case 125:
        s_t_config = (twai_timing_config_t)TWAI_TIMING_CONFIG_125KBITS();
        return true;
    case 250:
        s_t_config = (twai_timing_config_t)TWAI_TIMING_CONFIG_250KBITS();
        return true;
    case 500:
        s_t_config = (twai_timing_config_t)TWAI_TIMING_CONFIG_500KBITS();
        return true;
    case 1000:
        s_t_config = (twai_timing_config_t)TWAI_TIMING_CONFIG_1MBITS();
        return true;
    default:
        ESP_LOGW(TAG, "invalid CAN speed %d kbps, defaulting to 500", can_speed_kbps);
        s_t_config = (twai_timing_config_t)TWAI_TIMING_CONFIG_500KBITS();
        s_can_config.can_baud_rate_kbps = 500;
        return false;
    }
}

/* Task stacks come out of internal RAM, which on the ESP32-S3 board is the
 * scarce resource — by the time the dashboard is up, the largest free block
 * there is a few kilobytes. These two tasks are the whole receive path: the
 * TWAI driver installs and starts without complaint whether or not they exist,
 * so a failed xTaskCreate turns into a bus that is electrically alive and
 * completely silent — frames reach the controller, nobody reads the replies,
 * and the dashboard reports no VESC. Exactly the failure the navigator worker
 * had on the same board.
 *
 * So: check, and fall back to a stack in PSRAM. That is sound on the board
 * which needs it — it already runs its code from PSRAM
 * (CONFIG_SPIRAM_FETCH_INSTRUCTIONS), which keeps the cache enabled across a
 * flash write. */
static BaseType_t can_task_create(TaskFunction_t fn, const char *name,
                                  uint32_t stack, UBaseType_t prio,
                                  TaskHandle_t *out, BaseType_t core)
{
    BaseType_t ok = xTaskCreatePinnedToCore(fn, name, stack, NULL, prio, out, core);
    if (ok == pdPASS) return ok;

    ESP_LOGW(TAG, "no internal RAM for the %s stack (free=%u largest=%u)"
                  " — retrying in PSRAM", name,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    ok = xTaskCreatePinnedToCoreWithCaps(fn, name, stack, NULL, prio, out, core,
                                         MALLOC_CAP_SPIRAM);
    if (ok != pdPASS) ESP_LOGE(TAG, "%s task not created — CAN would be silent", name);
    return ok;
}

esp_err_t comm_can_start(int pin_tx, int pin_rx,
                         uint8_t controller_id, int can_speed_kbps)
{
    for (int i = 0; i < CAN_STATUS_MSGS_TO_STORE; i++) {
        stat_msgs  [i].id = -1;
        stat_msgs_2[i].id = -1;
        stat_msgs_3[i].id = -1;
        stat_msgs_4[i].id = -1;
        stat_msgs_5[i].id = -1;
        stat_msgs_6[i].id = -1;
    }
    for (int i = 0; i < RX_BUFFER_NUM; i++) {
        s_rx_buffer_device_id[i] = -1;
    }

    s_can_config.controller_id      = controller_id;
    s_can_config.can_baud_rate_kbps = can_speed_kbps;
    set_timing_for_speed(can_speed_kbps);

    if (!s_sem_init_done) {
        s_ping_sem    = xSemaphoreCreateBinary();
        s_send_mutex  = xSemaphoreCreateMutex();
        s_rx_done_sem = xSemaphoreCreateBinary();
        s_req_mutex   = xSemaphoreCreateMutex();
        s_scan_fw_sem = xSemaphoreCreateBinary();
        s_scan_fw_waiting = false;
        s_pong_id = 0;
        /* 4096: the dispatch chain fans out to every *_process_response handler
         * (RT data, LISP stats, IO, config, LISP code, quick-action panel); a
         * couple of them parse multi-hundred-byte frames. 3072 was marginal. */
        if (can_task_create(process_task, "can_proc", 4096, 8,
                            &s_process_task, 0) != pdPASS) {
            return ESP_ERR_NO_MEM;   /* nothing would decode what arrives */
        }
        s_sem_init_done = true;
    }

    /* A 1 KB SET_MCCONF fragments into ~150 CAN frames (FILL_RX_BUFFER
     * @7B + FILL_RX_BUFFER_LONG @6B + PROCESS_RX_BUFFER). At 500 kbit/s
     * one frame is ~280 µs → the burst flushes in ~42 ms, but bursts
     * arrive faster than that from VESC Tool over BLE. tx_queue_len 20
     * overflowed and twai_transmit silently timed out mid-fragment →
     * VESC saw a hole in the reassembly buffer and dropped the whole
     * write. 200 holds a full burst with headroom. */
    s_g_config.tx_queue_len = 200;
    s_g_config.rx_queue_len = 100;
    s_g_config.tx_io        = (gpio_num_t)pin_tx;
    s_g_config.rx_io        = (gpio_num_t)pin_rx;

    esp_err_t err = twai_driver_install(&s_g_config, &s_t_config, &s_f_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "twai_driver_install failed: %s", esp_err_to_name(err));
        return err;
    }
    err = twai_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "twai_start failed: %s", esp_err_to_name(err));
        twai_driver_uninstall();
        return err;
    }

    s_stop_rx = false;
    if (can_task_create(rx_task, "can_rx", 3072, 8, NULL, 0) != pdPASS) {
        twai_stop();
        twai_driver_uninstall();
        return ESP_ERR_NO_MEM;       /* a silent bus is worse than a refused one */
    }

    s_init_done = true;
    ESP_LOGI(TAG, "TWAI up: TX=%d RX=%d ID=%u %d kbps",
             pin_tx, pin_rx, controller_id, s_can_config.can_baud_rate_kbps);
    return ESP_OK;
}

void comm_can_stop(void)
{
    if (!s_init_done) return;

    xSemaphoreTake(s_send_mutex, portMAX_DELAY);
    s_init_done = false;
    xSemaphoreGive(s_send_mutex);

    s_stop_rx = true;
    while (s_rx_running) {
        vTaskDelay(1);
    }

    twai_stop();
    twai_driver_uninstall();
}

esp_err_t comm_can_reinit(uint8_t controller_id, int can_speed_kbps)
{
    ESP_LOGI(TAG, "reinit ID=%u speed=%d kbps", controller_id, can_speed_kbps);
    int prev_tx = s_g_config.tx_io;
    int prev_rx = s_g_config.rx_io;

    comm_can_stop();
    vTaskDelay(pdMS_TO_TICKS(100));

    for (int i = 0; i < RX_BUFFER_NUM; i++) {
        s_rx_buffer_device_id[i] = -1;
    }
    s_can_config.controller_id      = controller_id;
    s_can_config.can_baud_rate_kbps = can_speed_kbps;
    set_timing_for_speed(can_speed_kbps);

    esp_err_t err = twai_driver_install(&s_g_config, &s_t_config, &s_f_config);
    if (err != ESP_OK) return err;
    err = twai_start();
    if (err != ESP_OK) {
        twai_driver_uninstall();
        return err;
    }

    s_stop_rx = false;
    if (can_task_create(rx_task, "can_rx", 3072, 8, NULL, 0) != pdPASS) {
        twai_stop();
        twai_driver_uninstall();
        return ESP_ERR_NO_MEM;
    }
    s_init_done = true;
    ESP_LOGI(TAG, "reinit ok TX=%d RX=%d ID=%u %d kbps",
             prev_tx, prev_rx, controller_id, s_can_config.can_baud_rate_kbps);
    return ESP_OK;
}

bool comm_can_is_running(void)
{
    return s_init_done;
}

void comm_can_transmit_eid(uint32_t id, const uint8_t *data, uint8_t len)
{
    (void)transmit_eid_internal(id, data, len, false);
}

static bool transmit_eid_internal(uint32_t id, const uint8_t *data,
                                  uint8_t len, bool single_shot)
{
    if (!s_init_done) return false;
    if (len > 8) len = 8;

    twai_message_t tx_msg = {0};
    tx_msg.extd            = 1;
    tx_msg.ss              = single_shot ? 1 : 0;
    tx_msg.identifier      = id;
    tx_msg.data_length_code = len;
    if (len) memcpy(tx_msg.data, data, len);

    xSemaphoreTake(s_send_mutex, portMAX_DELAY);
    if (!s_init_done) {
        xSemaphoreGive(s_send_mutex);
        return false;
    }
    esp_err_t err = twai_transmit(&tx_msg, pdMS_TO_TICKS(5));
    xSemaphoreGive(s_send_mutex);
    if (err == ESP_OK) {
        log_frame(true, id, true, false, data, len);
        return true;
    }
    return false;
}

static void log_frame(bool tx, uint32_t id, bool extd, bool rtr,
                      const uint8_t *data, uint8_t dlc)
{
    if (dlc > 8) dlc = 8;
    can_frame_t e;
    e.ms = (uint32_t)(esp_timer_get_time() / 1000);
    e.id = id;
    e.dlc = dlc;
    e.tx = tx;
    e.extd = extd;
    e.rtr = rtr;
    memset(e.data, 0, sizeof(e.data));
    if (data && dlc) memcpy(e.data, data, dlc);

    portENTER_CRITICAL(&s_log_mux);
    s_frame_log[s_frame_log_head] = e;
    s_frame_log_head = (s_frame_log_head + 1) % CAN_FRAME_LOG_SIZE;
    if (s_frame_log_count < CAN_FRAME_LOG_SIZE) s_frame_log_count++;
    if (tx) s_tx_frames++; else s_rx_frames++;
    portEXIT_CRITICAL(&s_log_mux);
}

size_t comm_can_log_read(can_frame_t *out, size_t max)
{
    if (!out || max == 0) return 0;
    portENTER_CRITICAL(&s_log_mux);
    size_t n = s_frame_log_count;
    if (n > max) n = max;
    uint32_t start = (s_frame_log_head + CAN_FRAME_LOG_SIZE - (uint32_t)n)
                     % CAN_FRAME_LOG_SIZE;
    for (size_t i = 0; i < n; i++) {
        out[i] = s_frame_log[(start + i) % CAN_FRAME_LOG_SIZE];
    }
    portEXIT_CRITICAL(&s_log_mux);
    return n;
}

bool comm_can_get_stats(can_bus_stats_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->running       = s_init_done;
    out->controller_id = s_can_config.controller_id;
    out->speed_kbps    = (uint16_t)s_can_config.can_baud_rate_kbps;
    out->recoveries    = s_recoveries;
    portENTER_CRITICAL(&s_log_mux);
    out->rx_frames = s_rx_frames;
    out->tx_frames = s_tx_frames;
    portEXIT_CRITICAL(&s_log_mux);
    if (!s_init_done) return false;

    twai_status_info_t st;
    if (twai_get_status_info(&st) != ESP_OK) return false;
    out->state            = (uint8_t)st.state;
    out->bus_errors       = st.bus_error_count;
    out->tx_error_counter = st.tx_error_counter;
    out->rx_error_counter = st.rx_error_counter;
    out->tx_failed        = st.tx_failed_count;
    out->arb_lost         = st.arb_lost_count;
    out->rx_missed        = st.rx_missed_count;
    out->rx_overrun       = st.rx_overrun_count;
    return true;
}

void comm_can_send_buffer(uint8_t controller_id, const uint8_t *data,
                          unsigned int len, uint8_t send)
{
    uint8_t send_buffer[8];

    if (len <= 6) {
        uint32_t ind = 0;
        send_buffer[ind++] = s_can_config.controller_id;
        send_buffer[ind++] = send;
        memcpy(send_buffer + ind, data, len);
        ind += len;
        comm_can_transmit_eid(controller_id |
                              ((uint32_t)CAN_PACKET_PROCESS_SHORT_BUFFER << 8),
                              send_buffer, ind);
        return;
    }

    unsigned int end_a = 0;
    for (unsigned int i = 0; i < len; i += 7) {
        if (i > 255) break;
        end_a = i + 7;

        uint8_t send_len = 7;
        send_buffer[0] = (uint8_t)i;

        if ((i + 7) <= len) {
            memcpy(send_buffer + 1, data + i, send_len);
        } else {
            send_len = (uint8_t)(len - i);
            memcpy(send_buffer + 1, data + i, send_len);
        }
        comm_can_transmit_eid(controller_id |
                              ((uint32_t)CAN_PACKET_FILL_RX_BUFFER << 8),
                              send_buffer, send_len + 1);
    }

    for (unsigned int i = end_a; i < len; i += 6) {
        uint8_t send_len = 6;
        send_buffer[0] = (uint8_t)(i >> 8);
        send_buffer[1] = (uint8_t)(i & 0xFF);

        if ((i + 6) <= len) {
            memcpy(send_buffer + 2, data + i, send_len);
        } else {
            send_len = (uint8_t)(len - i);
            memcpy(send_buffer + 2, data + i, send_len);
        }
        comm_can_transmit_eid(controller_id |
                              ((uint32_t)CAN_PACKET_FILL_RX_BUFFER_LONG << 8),
                              send_buffer, send_len + 2);
    }

    uint32_t ind = 0;
    send_buffer[ind++] = s_can_config.controller_id;
    send_buffer[ind++] = send;
    send_buffer[ind++] = (uint8_t)(len >> 8);
    send_buffer[ind++] = (uint8_t)(len & 0xFF);
    unsigned short crc = crc16(data, len);
    send_buffer[ind++] = (uint8_t)(crc >> 8);
    send_buffer[ind++] = (uint8_t)(crc & 0xFF);

    comm_can_transmit_eid(controller_id |
                          ((uint32_t)CAN_PACKET_PROCESS_RX_BUFFER << 8),
                          send_buffer, ind);
}

static bool bridge_take_if_match(const uint8_t *data, unsigned int len)
{
    if (len == 0) return false;

    uint8_t  prefix[VESC_LINK_REPLY_PREFIX_MAX];
    uint8_t  plen;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);

    portENTER_CRITICAL(&s_bridge_mux);
    if (!s_bridge_pending) {
        portEXIT_CRITICAL(&s_bridge_mux);
        return false;
    }
    if (now - s_bridge_sent_ms > BRIDGE_REPLY_WINDOW_MS) {
        s_bridge_pending = false;        /* never answered — drop the tag */
        portEXIT_CRITICAL(&s_bridge_mux);
        return false;
    }
    plen = s_bridge_prefix_len;
    memcpy(prefix, (const void *)s_bridge_prefix, plen);
    portEXIT_CRITICAL(&s_bridge_mux);

    if (!vesc_link_reply_matches(data, len, prefix, plen)) return false;

    portENTER_CRITICAL(&s_bridge_mux);
    bool claimed = s_bridge_pending;     /* the send may have re-armed it */
    s_bridge_pending = false;
    portEXIT_CRITICAL(&s_bridge_mux);
    return claimed;
}

bool comm_can_take_reply_from_bridge(void)
{
    bool v = s_delivering_bridge_reply;
    s_delivering_bridge_reply = false;
    return v;
}

void comm_can_send_buffer_sync(uint8_t controller_id, const uint8_t *data,
                               unsigned int len, uint8_t send,
                               uint32_t reply_timeout_ms)
{
    if (!s_init_done || !s_rx_done_sem || !s_req_mutex) {
        comm_can_send_buffer(controller_id, data, len, send);
        return;
    }
    /* Drain any stale completion, send, then wait (bounded) for this request's
     * reply to be reassembled and delivered before returning, so the caller
     * won't fire the next poll while this reply is still streaming in. The
     * request lock is shared with the phone bridge, whose requests arrive on
     * another task (see comm_can_send_buffer_from_phone). */
    xSemaphoreTake(s_req_mutex, portMAX_DELAY);
    xSemaphoreTake(s_rx_done_sem, 0);
    comm_can_send_buffer(controller_id, data, len, send);
    xSemaphoreTake(s_rx_done_sem, pdMS_TO_TICKS(reply_timeout_ms));
    xSemaphoreGive(s_req_mutex);
}

void comm_can_send_buffer_from_phone(uint8_t controller_id, const uint8_t *data,
                                     unsigned int len, uint8_t send,
                                     uint32_t reply_timeout_ms)
{
    if (!s_init_done || !s_req_mutex || !s_rx_done_sem) {
        comm_can_send_buffer(controller_id, data, len, send);
        return;
    }

    /* Take the same rail as the dashboard polls: at most one request — and so
     * one reply stream — from this node can be in flight at a time. */
    xSemaphoreTake(s_req_mutex, portMAX_DELAY);
    xSemaphoreTake(s_rx_done_sem, 0);

    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    uint8_t  prefix[BRIDGE_PREFIX_MAX];
    uint8_t  prefix_len = 0;
    prefix_len = vesc_link_reply_prefix(data, len, prefix);
    /* Arm only after the prefix is fully written: bridge_take_if_match runs on
     * the CAN decode task the moment the answer lands. */
    portENTER_CRITICAL(&s_bridge_mux);
    memcpy((void *)s_bridge_prefix, prefix, prefix_len);
    s_bridge_prefix_len = prefix_len;
    s_bridge_sent_ms    = now_ms;
    s_bridge_pending    = true;
    portEXIT_CRITICAL(&s_bridge_mux);

    comm_can_send_buffer(controller_id, data, len, send);
    BaseType_t got = xSemaphoreTake(s_rx_done_sem, pdMS_TO_TICKS(reply_timeout_ms));
    if (got != pdTRUE) {
        /* No answer (the SET_* family has none, or the reply was lost). Drop
         * the tag: leaving it armed would let the display's next poll reply of
         * the same command — a selective dataset with a different mask — be
         * handed to the phone as if it had asked for it. */
        portENTER_CRITICAL(&s_bridge_mux);
        s_bridge_pending = false;
        portEXIT_CRITICAL(&s_bridge_mux);
    }
    xSemaphoreGive(s_req_mutex);
}

uint8_t comm_can_get_local_id(void)
{
    return s_can_config.controller_id;
}

void comm_can_set_fw_info(const char *hw_name, uint8_t major, uint8_t minor,
                          const uint8_t *uuid, unsigned int uuid_len)
{
    if (hw_name) {
        strncpy(s_fw_hw_name, hw_name, sizeof(s_fw_hw_name) - 1);
        s_fw_hw_name[sizeof(s_fw_hw_name) - 1] = '\0';
    }
    s_fw_major = major;
    s_fw_minor = minor;
    memset(s_fw_uuid, 0, sizeof(s_fw_uuid));
    if (uuid && uuid_len) {
        if (uuid_len > sizeof(s_fw_uuid)) uuid_len = sizeof(s_fw_uuid);
        memcpy(s_fw_uuid, uuid, uuid_len);
    }
}

/* A request addressed to US, not a reply to something we asked for.
 *
 * The only one we serve is COMM_FW_VERSION (a bare one-byte payload), which is
 * what VESC Tool sends to every node that answered its CAN-scan ping — nodes
 * that stay quiet are listed as "Unknown". The reply layout matches the VESC
 * firmware's commands.c so VESC Tool's parser is happy:
 *
 *   [COMM_FW_VERSION][major][minor][hw name + NUL][uuid 12]
 *   [pairing_done][test_version][hw_type][custom_config][phase_filters]
 *
 * Sent back with send=1, which tells the node that forwarded the request to
 * pass our answer up its own interface (USB / BLE) to VESC Tool.
 *
 * Returns true when it handled the payload, i.e. the caller must NOT also
 * feed it to the packet handler (which parses COMM_FW_VERSION as a REPLY and
 * would read our own request as a garbage version). */
static bool serve_request(const uint8_t *data, unsigned int len, uint8_t sender_id)
{
    if (len != 1 || data[0] != COMM_FW_VERSION) return false;

    uint8_t buf[64];
    int32_t ind = 0;
    buf[ind++] = COMM_FW_VERSION;
    buf[ind++] = s_fw_major;
    buf[ind++] = s_fw_minor;

    size_t n = strlen(s_fw_hw_name);
    memcpy(buf + ind, s_fw_hw_name, n + 1);   /* including the NUL */
    ind += (int32_t)n + 1;

    memcpy(buf + ind, s_fw_uuid, sizeof(s_fw_uuid));
    ind += (int32_t)sizeof(s_fw_uuid);

    buf[ind++] = 0;                      /* pairing_done   */
    buf[ind++] = 0;                      /* test fw number */
    buf[ind++] = HW_TYPE_CUSTOM_MODULE;  /* not a motor controller */
    buf[ind++] = 0;                      /* custom config count */
    buf[ind++] = 0;                      /* no phase filters */

    comm_can_send_buffer(sender_id, buf, (unsigned int)ind, 1);
    ESP_LOGI(TAG, "answered FW_VERSION to id %u as \"%s\" %u.%02u",
             sender_id, s_fw_hw_name, s_fw_major, s_fw_minor);
    return true;
}

/* Capture the reply to comm_can_scan_fw(): a payload beginning with
 * COMM_FW_VERSION that arrived from the armed target id. Parses firmware
 * major/minor and the NUL-terminated hardware name in the VESC layout
 *   [cmd][major][minor][hw name NUL][uuid 12][...].
 * Returns true when the payload was consumed by the scan probe. */
/* pdMS_TO_TICKS rounds down, and a 1-tick wait can expire almost at once
 * when the call lands just before the next 100 Hz tick. Every bounded scan
 * wait needs at least two ticks so a PONG has a full 10-20 ms to arrive. */
static TickType_t scan_ms_to_ticks(uint32_t ms)
{
    TickType_t t = pdMS_TO_TICKS(ms);
    return t < 2 ? 2 : t;
}

static bool scan_fw_capture(const uint8_t *data, unsigned int len,
                            uint8_t sender_id)
{
    if (!s_scan_fw_waiting) return false;
    if (len < 1 || data[0] != COMM_FW_VERSION) return false;
    if (sender_id != s_scan_fw_target) return false;

    if (len >= 3) {
        s_scan_fw_major = data[1];
        s_scan_fw_minor = data[2];
        size_t o = 0;
        for (unsigned int i = 3; i < len && data[i] != 0; i++) {
            if (o + 1 >= sizeof(s_scan_fw_name)) break;
            char c = (char)data[i];
            s_scan_fw_name[o++] = (c >= 0x20 && c < 0x7f) ? c : '?';
        }
        s_scan_fw_name[o] = '\0';
        s_scan_fw_ok = true;
    }
    s_scan_fw_waiting = false;
    xSemaphoreGive(s_scan_fw_sem);
    return true;
}

/* Hand a reassembled payload to the packet handler, tagging it when it is the
 * answer to the phone bridge's request. Requests addressed to us (the CAN-scan
 * FW_VERSION probe) are served here and never reach the handler. */
static void deliver_payload(const uint8_t *data, unsigned int len,
                            uint8_t sender_id)
{
    if (scan_fw_capture(data, len, sender_id)) return;
    if (serve_request(data, len, sender_id)) return;

    s_delivering_bridge_reply = bridge_take_if_match(data, len);
    if (s_packet_handler) s_packet_handler(data, len);
    s_delivering_bridge_reply = false;
}

bool comm_can_scan_ping(uint8_t controller_id, uint8_t *responder_id,
                        HW_TYPE *hw_type, uint32_t timeout_ms)
{
    if (!s_init_done || !s_ping_sem) return false;

    /* Single-shot: on a bus segment where nobody ACKs (wrong bitrate, loose
     * wire) a normal frame would be retried forever and fill the TX queue. */
    uint8_t buffer[1] = { s_can_config.controller_id };
    xSemaphoreTake(s_ping_sem, 0);
    if (!transmit_eid_internal(controller_id |
                               ((uint32_t)CAN_PACKET_PING << 8),
                               buffer, 1, true)) {
        return false;
    }
    if (xSemaphoreTake(s_ping_sem, scan_ms_to_ticks(timeout_ms)) != pdTRUE) {
        return false;
    }
    if (s_pong_id != controller_id) return false;   /* stale/foreign PONG */
    if (responder_id) *responder_id = s_pong_id;
    if (hw_type) *hw_type = s_ping_hw_last;
    return true;
}

bool comm_can_scan_fw(uint8_t controller_id, uint32_t timeout_ms,
                      uint8_t *major, uint8_t *minor,
                      char *name, size_t name_sz)
{
    if (!s_init_done || !s_scan_fw_sem) return false;

    xSemaphoreTake(s_scan_fw_sem, 0);
    s_scan_fw_ok = false;
    s_scan_fw_major = 0;
    s_scan_fw_minor = 0;
    s_scan_fw_name[0] = '\0';
    s_scan_fw_target = controller_id;
    __sync_synchronize();
    s_scan_fw_waiting = true;

    uint8_t cmd = COMM_FW_VERSION;
    comm_can_send_buffer(controller_id, &cmd, 1, 0);

    bool got = xSemaphoreTake(s_scan_fw_sem, scan_ms_to_ticks(timeout_ms)) == pdTRUE;
    s_scan_fw_waiting = false;
    if (!got || !s_scan_fw_ok) return false;

    if (major) *major = s_scan_fw_major;
    if (minor) *minor = s_scan_fw_minor;
    if (name && name_sz) {
        strncpy(name, s_scan_fw_name, name_sz - 1);
        name[name_sz - 1] = '\0';
    }
    return true;
}

bool comm_can_ping(uint8_t controller_id, HW_TYPE *hw_type)
{
    return comm_can_scan_ping(controller_id, NULL, hw_type, 10);
}

void comm_can_set_duty(uint8_t controller_id, float duty)
{
    int32_t ind = 0;
    uint8_t  buffer[4];
    buffer_append_int32(buffer, (int32_t)(duty * 100000.0f), &ind);
    comm_can_transmit_eid(controller_id |
                          ((uint32_t)CAN_PACKET_SET_DUTY << 8), buffer, ind);
}

void comm_can_set_current(uint8_t controller_id, float current)
{
    int32_t ind = 0;
    uint8_t  buffer[4];
    buffer_append_int32(buffer, (int32_t)(current * 1000.0f), &ind);
    comm_can_transmit_eid(controller_id |
                          ((uint32_t)CAN_PACKET_SET_CURRENT << 8), buffer, ind);
}

void comm_can_set_current_brake(uint8_t controller_id, float current)
{
    int32_t ind = 0;
    uint8_t  buffer[4];
    buffer_append_int32(buffer, (int32_t)(current * 1000.0f), &ind);
    comm_can_transmit_eid(controller_id |
                          ((uint32_t)CAN_PACKET_SET_CURRENT_BRAKE << 8), buffer, ind);
}

void comm_can_set_rpm(uint8_t controller_id, float rpm)
{
    int32_t ind = 0;
    uint8_t  buffer[4];
    buffer_append_int32(buffer, (int32_t)rpm, &ind);
    comm_can_transmit_eid(controller_id |
                          ((uint32_t)CAN_PACKET_SET_RPM << 8), buffer, ind);
}

can_status_msg *comm_can_get_status_msg_id(int id)
{
    for (int i = 0; i < CAN_STATUS_MSGS_TO_STORE; i++) {
        if (stat_msgs[i].id == id) return &stat_msgs[i];
    }
    return NULL;
}
can_status_msg_2 *comm_can_get_status_msg_2_id(int id)
{
    for (int i = 0; i < CAN_STATUS_MSGS_TO_STORE; i++) {
        if (stat_msgs_2[i].id == id) return &stat_msgs_2[i];
    }
    return NULL;
}
can_status_msg_3 *comm_can_get_status_msg_3_id(int id)
{
    for (int i = 0; i < CAN_STATUS_MSGS_TO_STORE; i++) {
        if (stat_msgs_3[i].id == id) return &stat_msgs_3[i];
    }
    return NULL;
}
can_status_msg_4 *comm_can_get_status_msg_4_id(int id)
{
    for (int i = 0; i < CAN_STATUS_MSGS_TO_STORE; i++) {
        if (stat_msgs_4[i].id == id) return &stat_msgs_4[i];
    }
    return NULL;
}
can_status_msg_5 *comm_can_get_status_msg_5_id(int id)
{
    for (int i = 0; i < CAN_STATUS_MSGS_TO_STORE; i++) {
        if (stat_msgs_5[i].id == id) return &stat_msgs_5[i];
    }
    return NULL;
}
can_status_msg_6 *comm_can_get_status_msg_6_id(int id)
{
    for (int i = 0; i < CAN_STATUS_MSGS_TO_STORE; i++) {
        if (stat_msgs_6[i].id == id) return &stat_msgs_6[i];
    }
    return NULL;
}

void comm_can_set_packet_handler(can_packet_handler_t handler)
{
    s_packet_handler = handler;
}

static void decode_msg(uint32_t eid, uint8_t *data8, int len)
{
    int32_t ind = 0;
    uint8_t crc_low, crc_high, commands_send;

    uint8_t       id  = eid & 0xFF;
    CAN_PACKET_ID cmd = (CAN_PACKET_ID)(eid >> 8);

    /* Messages addressed to us (or broadcast). */
    if (id == 255 || id == s_can_config.controller_id) {
        switch (cmd) {
        case CAN_PACKET_FILL_RX_BUFFER: {
            int buf_ind = -1;
            int offset  = data8[0];
            data8++; len--;

            for (int i = 0; i < RX_BUFFER_NUM; i++) {
                if (s_rx_buffer_device_id[i] == id) { buf_ind = i; break; }
            }
            if (buf_ind < 0 && offset == 0) {
                for (int i = 0; i < RX_BUFFER_NUM; i++) {
                    if (s_rx_buffer_device_id[i] == -1) {
                        buf_ind = i;
                        s_rx_buffer_device_id[i] = id;
                        break;
                    }
                }
            }
            if (buf_ind < 0) break;
            if (offset + len <= RX_BUFFER_SIZE) {
                memcpy(s_rx_buffer[buf_ind] + offset, data8, len);
            }
        } break;

        case CAN_PACKET_FILL_RX_BUFFER_LONG: {
            int buf_ind = -1;
            int offset  = (int)data8[0] << 8;
            offset |= data8[1];
            data8 += 2; len -= 2;

            for (int i = 0; i < RX_BUFFER_NUM; i++) {
                if (s_rx_buffer_device_id[i] == id) { buf_ind = i; break; }
            }
            if (buf_ind < 0 && offset == 0) {
                for (int i = 0; i < RX_BUFFER_NUM; i++) {
                    if (s_rx_buffer_device_id[i] == -1) {
                        buf_ind = i;
                        s_rx_buffer_device_id[i] = id;
                        break;
                    }
                }
            }
            if (buf_ind < 0) break;
            if ((offset + len) <= RX_BUFFER_SIZE) {
                memcpy(s_rx_buffer[buf_ind] + offset, data8, len);
            }
        } break;

        case CAN_PACKET_PROCESS_RX_BUFFER: {
            ind = 0;
            uint8_t last_id = data8[ind++];
            commands_send   = data8[ind++];

            if (commands_send == 0 || commands_send == 3) {
                s_rx_buffer_last_id = last_id;
            }
            s_rx_buffer_response_type = (commands_send == 3) ? 0 : 1;

            int rxbuf_len = (int)data8[ind++] << 8;
            rxbuf_len    |= (int)data8[ind++];
            if (rxbuf_len > RX_BUFFER_SIZE) break;

            int buf_ind = -1;
            for (int i = 0; i < RX_BUFFER_NUM; i++) {
                if (s_rx_buffer_device_id[i] == id) { buf_ind = i; break; }
            }
            if (buf_ind < 0) break;

            crc_high = data8[ind++];
            crc_low  = data8[ind++];

            if (crc16(s_rx_buffer[buf_ind], rxbuf_len) ==
                ((unsigned short)crc_high << 8 | (unsigned short)crc_low)) {
                deliver_payload(s_rx_buffer[buf_ind], (unsigned int)rxbuf_len,
                                last_id);
            } else {
                ESP_LOGW(TAG, "PROCESS_RX_BUFFER CRC mismatch (id=%u len=%d)", id, rxbuf_len);
            }
            s_rx_buffer_device_id[buf_ind] = -1;
            /* Transaction finished (delivered or CRC-dropped) — wake any waiter
             * so the next reply-expecting poll can go out (comm_can_send_buffer_sync). */
            if (s_rx_done_sem) xSemaphoreGive(s_rx_done_sem);
        } break;

        case CAN_PACKET_PROCESS_SHORT_BUFFER: {
            ind = 0;
            uint8_t last_id = data8[ind++];
            commands_send   = data8[ind++];
            if (commands_send == 0 || commands_send == 3) {
                s_rx_buffer_last_id = last_id;
            }
            s_rx_buffer_response_type = (commands_send == 3) ? 0 : 1;

            deliver_payload(data8 + ind, (unsigned int)(len - ind), last_id);
            if (s_rx_done_sem) xSemaphoreGive(s_rx_done_sem);
        } break;

        case CAN_PACKET_PING: {
            uint8_t buffer[2];
            buffer[0] = s_can_config.controller_id;
            buffer[1] = HW_TYPE_CUSTOM_MODULE;
            uint32_t pong_id = data8[0] | ((uint32_t)CAN_PACKET_PONG << 8);
            comm_can_transmit_eid(pong_id, buffer, 2);
        } break;

        case CAN_PACKET_PONG:
            s_pong_id = (len >= 1) ? data8[0] : 0;
            s_ping_hw_last = (len >= 2) ? (HW_TYPE)data8[1] : HW_TYPE_VESC_BMS;
            xSemaphoreGive(s_ping_sem);
            break;

        default:
            break;
        }
    }

    /* Broadcast STATUS_* frames — record latest per controller ID. */
    switch (cmd) {
    case CAN_PACKET_STATUS:
        for (int i = 0; i < CAN_STATUS_MSGS_TO_STORE; i++) {
            can_status_msg *t = &stat_msgs[i];
            if (t->id == id || t->id == -1) {
                ind = 0;
                t->id      = id;
                t->rx_time = xTaskGetTickCount();
                t->rpm     = (float)buffer_get_int32(data8, &ind);
                t->current = (float)buffer_get_int16(data8, &ind) / 10.0f;
                t->duty    = (float)buffer_get_int16(data8, &ind) / 1000.0f;
                break;
            }
        }
        break;
    case CAN_PACKET_STATUS_2:
        for (int i = 0; i < CAN_STATUS_MSGS_TO_STORE; i++) {
            can_status_msg_2 *t = &stat_msgs_2[i];
            if (t->id == id || t->id == -1) {
                ind = 0;
                t->id                = id;
                t->rx_time           = xTaskGetTickCount();
                t->amp_hours         = (float)buffer_get_int32(data8, &ind) / 1e4f;
                t->amp_hours_charged = (float)buffer_get_int32(data8, &ind) / 1e4f;
                break;
            }
        }
        break;
    case CAN_PACKET_STATUS_3:
        for (int i = 0; i < CAN_STATUS_MSGS_TO_STORE; i++) {
            can_status_msg_3 *t = &stat_msgs_3[i];
            if (t->id == id || t->id == -1) {
                ind = 0;
                t->id                 = id;
                t->rx_time            = xTaskGetTickCount();
                t->watt_hours         = (float)buffer_get_int32(data8, &ind) / 1e4f;
                t->watt_hours_charged = (float)buffer_get_int32(data8, &ind) / 1e4f;
                break;
            }
        }
        break;
    case CAN_PACKET_STATUS_4:
        for (int i = 0; i < CAN_STATUS_MSGS_TO_STORE; i++) {
            can_status_msg_4 *t = &stat_msgs_4[i];
            if (t->id == id || t->id == -1) {
                ind = 0;
                t->id          = id;
                t->rx_time     = xTaskGetTickCount();
                t->temp_fet    = (float)buffer_get_int16(data8, &ind) / 10.0f;
                t->temp_motor  = (float)buffer_get_int16(data8, &ind) / 10.0f;
                t->current_in  = (float)buffer_get_int16(data8, &ind) / 10.0f;
                t->pid_pos_now = (float)buffer_get_int16(data8, &ind) / 50.0f;
                break;
            }
        }
        break;
    case CAN_PACKET_STATUS_5:
        for (int i = 0; i < CAN_STATUS_MSGS_TO_STORE; i++) {
            can_status_msg_5 *t = &stat_msgs_5[i];
            if (t->id == id || t->id == -1) {
                ind = 0;
                t->id         = id;
                t->rx_time    = xTaskGetTickCount();
                t->tacho_value = buffer_get_int32(data8, &ind);
                t->v_in       = (float)buffer_get_int16(data8, &ind) / 1e1f;
                break;
            }
        }
        break;
    case CAN_PACKET_STATUS_6:
        for (int i = 0; i < CAN_STATUS_MSGS_TO_STORE; i++) {
            can_status_msg_6 *t = &stat_msgs_6[i];
            if (t->id == id || t->id == -1) {
                ind = 0;
                t->id      = id;
                t->rx_time = xTaskGetTickCount();
                t->adc_1   = buffer_get_float16(data8, 1e3f, &ind);
                t->adc_2   = buffer_get_float16(data8, 1e3f, &ind);
                t->adc_3   = buffer_get_float16(data8, 1e3f, &ind);
                t->ppm     = buffer_get_float16(data8, 1e3f, &ind);
                break;
            }
        }
        break;
    default:
        break;
    }
}

/* Bus-off recovery.
 *
 * Past 255 transmit errors the TWAI controller drops into BUS_OFF and STOPS,
 * and it never returns on its own: recovery must be requested, and once the
 * controller has counted 128 sequences of 11 recessive bits it sits in STOPPED
 * waiting for an explicit start. Skip this and the node is gone from the bus
 * until its power is cycled — every send returns silently, so RT polls, the
 * panel and PAS all stop at once with nothing in the log to explain it.
 *
 * Real on this hardware: 1 Mbit/s, three nodes, tens of thousands of bus errors
 * — the mill that grinds a node down to bus-off. Recovering does not remove the
 * errors, it removes the permanent death that follows them. */
static void can_health_check(void)
{
    static uint32_t s_last_ms;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (now - s_last_ms < 500) return;
    s_last_ms = now;

    twai_status_info_t st;
    if (twai_get_status_info(&st) != ESP_OK) return;

    if (st.state == TWAI_STATE_BUS_OFF) {
        ESP_LOGE(TAG, "TWAI bus-off (tx_err=%lu bus_err=%lu) — recovering",
                 (unsigned long)st.tx_error_counter,
                 (unsigned long)st.bus_error_count);
        twai_initiate_recovery();
    } else if (st.state == TWAI_STATE_STOPPED) {
        /* Only reachable after a completed recovery — comm_can_stop()
         * uninstalls the driver rather than leaving it stopped. */
        if (twai_start() == ESP_OK) {
            s_recoveries++;
            ESP_LOGW(TAG, "TWAI back on the bus (recovery #%lu)",
                     (unsigned long)s_recoveries);
        }
    }
}

bool comm_can_get_bus_health(uint32_t *bus_err, uint32_t *recoveries)
{
    if (bus_err)    *bus_err = 0;
    if (recoveries) *recoveries = 0;

    twai_status_info_t st;
    if (twai_get_status_info(&st) != ESP_OK) return false;  /* driver not up */

    if (bus_err)    *bus_err = (uint32_t)st.bus_error_count;
    if (recoveries) *recoveries = s_recoveries;
    return true;
}

static void rx_task(void *arg)
{
    (void)arg;
    s_rx_running = true;
    while (!s_stop_rx) {
        can_health_check();
        twai_message_t msg;
        if (twai_receive(&msg, pdMS_TO_TICKS(10)) == ESP_OK) {
            log_frame(false, msg.identifier, msg.extd != 0, msg.rtr != 0,
                      msg.data, msg.data_length_code);
            int next_write = s_rx_write + 1;
            if (next_write >= RXBUF_LEN) next_write = 0;
            if (next_write != s_rx_read) {
                s_rx_buf[s_rx_write] = msg;
                s_rx_write = next_write;
            }
            /* Same priority as us, so this doesn't preempt mid-burst: the
             * decoder runs as soon as we block on twai_receive again. */
            if (s_process_task) xTaskNotifyGive(s_process_task);
        }
    }
    s_rx_running = false;
    vTaskDelete(NULL);
}

static void process_task(void *arg)
{
    (void)arg;
    for (;;) {
        /* Woken by rx_task per frame; the 10 ms cap is only a safety net for
         * a frame that raced the notification (and keeps the old cadence if
         * the handle was ever missed). Clear-on-exit: a burst of notifies
         * collapses into one wake, then the drain loop below empties it all. */
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
        while (s_rx_read != s_rx_write) {
            twai_message_t *msg = &s_rx_buf[s_rx_read];
            int next_read = s_rx_read + 1;
            if (next_read >= RXBUF_LEN) next_read = 0;
            s_rx_read = next_read;

            if (msg->extd) {
                decode_msg(msg->identifier, msg->data, msg->data_length_code);
            }
        }
    }
}
