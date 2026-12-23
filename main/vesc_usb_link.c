/* VESC over USB host CDC-ACM (VESC USB VCP). See vesc_usb_link.h.
 *
 * Tasks:
 *   vesc_usb_rx   parses bytes from the CDC IN callback into VESC packets and
 *                 delivers them through vesc_link_deliver_tagged().
 *   vesc_usb_tx   drains the request ring, one request in flight, writes the
 *                 framed payload with cdc_acm_host_data_tx_blocking() and waits
 *                 for the answer (except send_mode 3 = no reply expected).
 *   vesc_usb_conn installs the USB host + CDC-ACM driver on first start, opens
 *                 the device (retrying while unplugged), handles disconnect and
 *                 reconnects. The USB host library event loop runs in its own
 *                 vesc_usb_lib task, as the IDF example requires.
 */

#include "vesc_usb_link.h"

#include "vesc_can/buffer.h"
#include "vesc_can/packet_parser.h"
#include "vesc_can/vesc_datatypes.h"
#include "vesc_can/vesc_link.h"

#include "esp_heap_caps.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "usb/usb_host.h"
#include "usb/cdc_acm_host.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "vesc_usb";

#define TX_PAYLOAD_MAX  PACKET_PARSER_MAX_PAYLOAD
#define TX_FRAME_MAX    (PACKET_PARSER_MAX_PAYLOAD + 8)
#define TX_RB_SIZE      4096
#define RX_RB_SIZE      4096

/* One queued request. Keep only 4-byte members: ring-buffer items are only
 * guaranteed 4-byte aligned. */
typedef struct {
    uint8_t  send_mode;
    uint8_t  wait;          /* caller is blocked in send_sync */
    uint8_t  from_bridge;   /* came from the phone's NUS bridge */
    uint8_t  _pad;
    uint16_t timeout_ms;
    uint16_t len;
    uint32_t queued_ms;
    /* payload follows */
} tx_hdr_t;

static RingbufHandle_t   s_tx_rb;
static RingbufHandle_t   s_rx_rb;
static TaskHandle_t      s_tx_task;
static TaskHandle_t      s_rx_task;
static TaskHandle_t      s_conn_task;
static TaskHandle_t      s_usb_lib_task;

static packet_parser_t  *s_parser;
static uint8_t          *s_frame;

static SemaphoreHandle_t s_reply_sem;
static SemaphoreHandle_t s_caller_sem;
static SemaphoreHandle_t s_disc_sem;
static SemaphoreHandle_t s_io_lock;      /* guards s_handle + TX/close */

static volatile bool     s_awaiting;
static volatile bool     s_inflight_from_bridge;
static volatile uint8_t  s_inflight_prefix[VESC_LINK_REPLY_PREFIX_MAX];
static volatile uint8_t  s_inflight_prefix_len;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t     s_timeouts;
static uint32_t     s_last_rt_ms;
static uint32_t     s_requests;
static uint32_t     s_replies;
static uint32_t     s_reconnects;

static volatile bool s_started;
static volatile bool s_connected;
static volatile bool s_link_lost;
static cdc_acm_dev_hdl_t s_handle;
static bool s_host_installed;
static bool s_wait_logged;

/* ---- USB host + CDC-ACM ---- */

static void usb_lib_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t event_flags = 0;
        usb_host_lib_handle_events(portMAX_DELAY, &event_flags);
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            usb_host_device_free_all();
        }
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_ALL_FREE) {
            ESP_LOGI(TAG, "USB: all devices freed");
        }
    }
}

static bool on_cdc_rx(const uint8_t *data, size_t data_len, void *arg)
{
    (void)arg;
    if (!s_rx_rb || !data || data_len == 0) return true;
    if (xRingbufferSend(s_rx_rb, data, data_len, 0) != pdTRUE) {
        ESP_LOGW(TAG, "RX ring full — %u bytes dropped", (unsigned)data_len);
    }
    return true;
}

static void on_cdc_event(const cdc_acm_host_dev_event_data_t *event, void *ctx)
{
    (void)ctx;
    switch (event->type) {
    case CDC_ACM_HOST_DEVICE_DISCONNECTED:
        s_connected = false;
        s_link_lost = true;
        if (s_disc_sem) xSemaphoreGive(s_disc_sem);
        ESP_LOGW(TAG, "USB VCP disconnected");
        break;
    case CDC_ACM_HOST_ERROR:
        ESP_LOGE(TAG, "USB CDC-ACM error: %d", event->data.error);
        break;
    case CDC_ACM_HOST_SERIAL_STATE:
        /* DSR/DCD/RI changes — VESC ignores these. */
        break;
    default:
        break;
    }
}

static esp_err_t install_usb_host(void)
{
    if (s_host_installed) return ESP_OK;

    const usb_host_config_t host_config = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
    };
    esp_err_t err = usb_host_install(&host_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "usb_host_install failed: %s", esp_err_to_name(err));
        return err;
    }
    if (xTaskCreate(usb_lib_task, "vesc_usb_lib", 4096, NULL, 10,
                    &s_usb_lib_task) != pdPASS) {
        ESP_LOGE(TAG, "cannot create USB library task");
        usb_host_uninstall();
        return ESP_ERR_NO_MEM;
    }
    err = cdc_acm_host_install(NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "cdc_acm_host_install failed: %s", esp_err_to_name(err));
        return err;
    }
    s_host_installed = true;
    ESP_LOGI(TAG, "USB host + CDC-ACM driver installed");
    return ESP_OK;
}

static void close_cdc(void)
{
    xSemaphoreTake(s_io_lock, portMAX_DELAY);
    cdc_acm_dev_hdl_t h = s_handle;
    s_handle = NULL;
    s_connected = false;
    xSemaphoreGive(s_io_lock);
    if (h) cdc_acm_host_close(h);
}

static void usb_conn_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (!s_started) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        if (!s_host_installed) {
            if (install_usb_host() != ESP_OK) {
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
        }

        if (!s_connected) {
            const cdc_acm_host_device_config_t dev_cfg = {
                .connection_timeout_ms = 500,
                .out_buffer_size = 512,
                .in_buffer_size = 512,
                .event_cb = on_cdc_event,
                .data_cb = on_cdc_rx,
                .user_arg = NULL,
            };
            cdc_acm_dev_hdl_t h = NULL;
            esp_err_t err = cdc_acm_host_open(CDC_HOST_ANY_VID, CDC_HOST_ANY_PID,
                                              0, &dev_cfg, &h);
            if (err != ESP_OK) {
                if (!s_wait_logged) {
                    s_wait_logged = true;
                    ESP_LOGI(TAG, "waiting for a VESC USB VCP device");
                }
                vTaskDelay(pdMS_TO_TICKS(200));
                continue;
            }

            /* VESC's USB CDC is a 115200 8N1 serial port; the baud rate is
             * virtual on full-speed USB, but VESC Tool sends the same line
             * coding and some firmwares expect DTR raised. */
            const cdc_acm_line_coding_t lc = {
                .dwDTERate = 115200,
                .bCharFormat = 0,   /* 1 stop bit */
                .bParityType = 0,   /* no parity */
                .bDataBits = 8,
            };
            cdc_acm_host_line_coding_set(h, &lc);
            cdc_acm_host_set_control_line_state(h, true, true);

            s_link_lost = false;
            xSemaphoreTake(s_io_lock, portMAX_DELAY);
            s_handle = h;
            s_connected = true;
            xSemaphoreGive(s_io_lock);
            s_wait_logged = false;
            ESP_LOGI(TAG, "VESC USB VCP connected");
        }

        /* Wait for a disconnect or for the setting to switch away. */
        xSemaphoreTake(s_disc_sem, pdMS_TO_TICKS(250));
        if (!s_started || s_link_lost) {
            const bool was_connected = s_connected;
            close_cdc();
            s_link_lost = false;
            if (s_parser) packet_parser_reset(s_parser);
            s_awaiting = false;
            s_inflight_from_bridge = false;
            s_inflight_prefix_len = 0;
            if (was_connected && s_started) {
                portENTER_CRITICAL(&s_mux);
                s_reconnects++;
                portEXIT_CRITICAL(&s_mux);
            }
        }
    }
}

/* ---- RX: bytes -> VESC packets ---- */

static void on_packet(const uint8_t *data, uint16_t len)
{
    if (len == 0) return;

    const bool is_async = (data[0] == COMM_LISP_PRINT ||
                           data[0] == COMM_PRINT ||
                           data[0] == COMM_PLOT_DATA);
    const bool for_phone = s_awaiting && s_inflight_from_bridge && !is_async &&
                           vesc_link_reply_matches(
                               data, len,
                               (const uint8_t *)s_inflight_prefix,
                               s_inflight_prefix_len);

    vesc_link_deliver_tagged(data, len, for_phone);

    if (!is_async && s_awaiting) {
        portENTER_CRITICAL(&s_mux);
        s_replies++;
        portEXIT_CRITICAL(&s_mux);
        xSemaphoreGive(s_reply_sem);
    }
}

static void rx_task(void *arg)
{
    (void)arg;
    for (;;) {
        size_t sz = 0;
        uint8_t *b = xRingbufferReceive(s_rx_rb, &sz, portMAX_DELAY);
        if (!b) continue;
        for (size_t i = 0; i < sz; i++) {
            packet_parser_process_byte(s_parser, b[i], on_packet);
        }
        vRingbufferReturnItem(s_rx_rb, b);
    }
}

/* ---- TX: one request at a time ---- */

static void tx_task(void *arg)
{
    (void)arg;
    for (;;) {
        size_t sz = 0;
        tx_hdr_t *it = xRingbufferReceive(s_tx_rb, &sz, portMAX_DELAY);
        if (!it) continue;

        const uint8_t *payload = (const uint8_t *)(it + 1);
        const uint16_t plen = it->len;
        const bool wait = it->wait != 0;
        const uint8_t mode = it->send_mode;
        const uint16_t tmo = it->timeout_ms;
        const bool bridge = it->from_bridge != 0;

        uint8_t reply_prefix[VESC_LINK_REPLY_PREFIX_MAX];
        const uint8_t reply_prefix_len =
            vesc_link_reply_prefix(payload, plen, reply_prefix);

        uint16_t flen = packet_build_frame(payload, plen, s_frame, TX_FRAME_MAX);
        vRingbufferReturnItem(s_tx_rb, it);
        if (flen == 0) {
            ESP_LOGW(TAG, "payload of %u B does not fit a frame", (unsigned)plen);
            if (wait) xSemaphoreGive(s_caller_sem);
            continue;
        }

        xSemaphoreTake(s_reply_sem, 0);     /* drop a stale reply */

        memcpy((void *)s_inflight_prefix, reply_prefix, reply_prefix_len);
        s_inflight_prefix_len = reply_prefix_len;
        s_inflight_from_bridge = bridge;
        s_awaiting = (mode != 3);

        portENTER_CRITICAL(&s_mux);
        s_requests++;
        portEXIT_CRITICAL(&s_mux);

        const int64_t t0 = esp_timer_get_time();
        esp_err_t err = ESP_ERR_INVALID_STATE;
        xSemaphoreTake(s_io_lock, portMAX_DELAY);
        if (s_connected && s_handle) {
            err = cdc_acm_host_data_tx_blocking(s_handle, s_frame, flen, 100);
        }
        xSemaphoreGive(s_io_lock);

        if (err == ESP_OK && mode != 3) {
            if (xSemaphoreTake(s_reply_sem, pdMS_TO_TICKS(tmo)) == pdTRUE) {
                const uint32_t rt = (uint32_t)((esp_timer_get_time() - t0) / 1000);
                portENTER_CRITICAL(&s_mux);
                s_last_rt_ms = rt;
                portEXIT_CRITICAL(&s_mux);
            } else {
                portENTER_CRITICAL(&s_mux);
                s_timeouts++;
                portEXIT_CRITICAL(&s_mux);
            }
        } else if (err != ESP_OK && mode != 3) {
            portENTER_CRITICAL(&s_mux);
            s_timeouts++;
            portEXIT_CRITICAL(&s_mux);
        }

        s_awaiting = false;
        s_inflight_from_bridge = false;
        s_inflight_prefix_len = 0;
        if (wait) xSemaphoreGive(s_caller_sem);
    }
}

static void enqueue(uint8_t target, const uint8_t *data, unsigned int len,
                    uint8_t send_mode, uint32_t timeout_ms, bool wait,
                    bool from_bridge)
{
    (void)target;   /* point-to-point USB VCP: the controller is the peer */
    if (!s_tx_rb || len == 0) return;
    if (len > TX_PAYLOAD_MAX) {
        ESP_LOGW(TAG, "payload of %u B is too large to send", len);
        return;
    }

    union {
        tx_hdr_t h;
        uint8_t raw[sizeof(tx_hdr_t) + 256];
    } buf;
    const size_t need = sizeof(tx_hdr_t) + len;
    uint8_t *item = buf.raw;
    uint8_t *heap = NULL;
    if (need > sizeof(buf.raw)) {
        heap = heap_caps_malloc(need, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!heap) return;
        item = heap;
    }

    tx_hdr_t *h = (tx_hdr_t *)item;
    h->send_mode = send_mode;
    h->wait = wait ? 1 : 0;
    h->from_bridge = from_bridge ? 1 : 0;
    h->timeout_ms = (uint16_t)(timeout_ms > UINT16_MAX ? UINT16_MAX : timeout_ms);
    h->len = (uint16_t)len;
    h->queued_ms = (uint32_t)(esp_timer_get_time() / 1000);
    memcpy(item + sizeof(tx_hdr_t), data, len);

    if (xRingbufferSend(s_tx_rb, item, need, 0) != pdTRUE) {
        ESP_LOGW(TAG, "TX ring full — request 0x%02X dropped", data[0]);
        if (wait) xSemaphoreGive(s_caller_sem);
    }
    if (heap) heap_caps_free(heap);
}

/* ---- vesc_link backend ---- */

static void ops_send(uint8_t target, const uint8_t *data, unsigned int len,
                     uint8_t send_mode)
{
    enqueue(target, data, len, send_mode,
            CONFIG_VESC_USB_SYNC_TIMEOUT_MS, false, false);
}

static void ops_send_from_phone(uint8_t target, const uint8_t *data,
                                unsigned int len, uint8_t send_mode)
{
    enqueue(target, data, len, send_mode,
            CONFIG_VESC_USB_SYNC_TIMEOUT_MS, false, true);
}

static void ops_send_sync(uint8_t target, const uint8_t *data, unsigned int len,
                          uint8_t send_mode, uint32_t timeout_ms)
{
    if (!s_caller_sem) return;
    xSemaphoreTake(s_caller_sem, 0);
    enqueue(target, data, len, send_mode, timeout_ms, true, false);
    xSemaphoreTake(s_caller_sem, pdMS_TO_TICKS(timeout_ms + 100));
}

static bool ops_is_up(void)
{
    return s_connected;
}

static bool ops_health_text(char *buf, size_t n)
{
    vesc_usb_telem_t t;
    vesc_usb_link_get_telem(&t);
    if (!t.started) {
        snprintf(buf, n, "USB: not started");
    } else if (t.connected) {
        if (t.last_rt_ms) {
            snprintf(buf, n, "USB: connected, %u ms round trip\nDrops: %lu",
                     (unsigned)t.last_rt_ms, (unsigned long)t.reconnects);
        } else {
            snprintf(buf, n, "USB: connected, waiting for an answer");
        }
    } else {
        snprintf(buf, n, "USB: waiting for VESC (VCP)");
    }
    return true;
}

static const vesc_link_ops_t s_ops = {
    .send            = ops_send,
    .send_sync       = ops_send_sync,
    .send_from_phone = ops_send_from_phone,
    .is_up           = ops_is_up,
    .health_text     = ops_health_text,
};

/* ---- public API ---- */

void vesc_usb_link_init(void)
{
    if (s_tx_task) return;

    s_parser = heap_caps_malloc(sizeof(packet_parser_t),
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_frame = heap_caps_malloc(TX_FRAME_MAX,
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_parser || !s_frame) {
        ESP_LOGE(TAG, "out of memory — USB link unavailable");
        return;
    }
    packet_parser_init(s_parser);

    s_reply_sem  = xSemaphoreCreateBinary();
    s_caller_sem = xSemaphoreCreateBinary();
    s_disc_sem   = xSemaphoreCreateBinary();
    s_io_lock    = xSemaphoreCreateMutex();
    s_tx_rb      = xRingbufferCreate(TX_RB_SIZE, RINGBUF_TYPE_NOSPLIT);
    s_rx_rb      = xRingbufferCreate(RX_RB_SIZE, RINGBUF_TYPE_NOSPLIT);
    if (!s_reply_sem || !s_caller_sem || !s_disc_sem || !s_io_lock ||
        !s_tx_rb || !s_rx_rb) {
        ESP_LOGE(TAG, "queue allocation failed — USB link unavailable");
        return;
    }

    xTaskCreatePinnedToCore(rx_task, "vesc_usb_rx", 4096, NULL, 8, &s_rx_task, 0);
    xTaskCreatePinnedToCore(tx_task, "vesc_usb_tx", 4096, NULL, 5, &s_tx_task, 0);
    xTaskCreatePinnedToCore(usb_conn_task, "vesc_usb_conn", 4096, NULL, 4,
                            &s_conn_task, 0);

    vesc_link_register_usb(&s_ops);
    ESP_LOGI(TAG, "USB VCP backend ready");
}

void vesc_usb_link_start(void)
{
    if (!s_tx_task) return;
    s_wait_logged = false;
    s_link_lost = false;
    s_started = true;
    ESP_LOGI(TAG, "USB VCP selected — looking for VESC");
}

void vesc_usb_link_stop(void)
{
    if (!s_tx_task) return;
    s_started = false;
    if (s_disc_sem) xSemaphoreGive(s_disc_sem);
    s_connected = false;
}

void vesc_usb_link_get_telem(vesc_usb_telem_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->started = s_started;
    out->connected = s_connected;
    portENTER_CRITICAL(&s_mux);
    out->reconnects = s_reconnects;
    out->timeouts = s_timeouts;
    out->last_rt_ms = s_last_rt_ms;
    out->requests = s_requests;
    out->replies = s_replies;
    portEXIT_CRITICAL(&s_mux);
}
