/*
    Copyright 2026 ESP32-P4 Android Auto / VESC Display (GPL-3.0).

    See vesc_link.h. Thin dispatcher: the CAN branch calls comm_can directly
    (same component, no indirection worth paying for), the BLE branch goes
    through the ops table the backend in main/ registers at boot.
*/

#include "vesc_can/vesc_link.h"

#include "vesc_can/comm_can.h"
#include "vesc_can/vesc_datatypes.h"

#include "esp_log.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "vesc_link";

/* CAN reply budget. Was a literal 60 at every poll site; a CAN round trip is
 * a few ms, so this is already generous. */
#define CAN_SYNC_TIMEOUT_MS 60

static vesc_link_mode_t           s_mode = VESC_LINK_MODE_CAN;
static const vesc_link_ops_t     *s_ble;
static const vesc_link_ops_t     *s_usb;
static vesc_link_packet_handler_t s_handler;
/* Set by the transports around the handler call; read by the NUS bridge from
 * inside it (vesc_link_reply_for_phone). */
static volatile bool              s_reply_for_phone;

static const vesc_link_ops_t *active_ops(void)
{
    if (s_mode == VESC_LINK_MODE_BLE) return s_ble;
    if (s_mode == VESC_LINK_MODE_USB) return s_usb;
    return NULL;
}

static const char *mode_name(vesc_link_mode_t mode)
{
    switch (mode) {
        case VESC_LINK_MODE_BLE: return "BLE";
        case VESC_LINK_MODE_USB: return "USB";
        default:                 return "CAN";
    }
}

void vesc_link_register_ble(const vesc_link_ops_t *ops)
{
    s_ble = ops;
}

void vesc_link_register_usb(const vesc_link_ops_t *ops)
{
    s_usb = ops;
}

void vesc_link_set_mode(vesc_link_mode_t mode)
{
    const vesc_link_ops_t *ops = (mode == VESC_LINK_MODE_BLE) ? s_ble
                               : (mode == VESC_LINK_MODE_USB) ? s_usb : NULL;
    if (mode != VESC_LINK_MODE_CAN && !ops) {
        ESP_LOGE(TAG, "%s mode requested but no backend registered — staying on CAN",
                 mode_name(mode));
        return;
    }
    if (s_mode == mode) return;
    s_mode = mode;
    ESP_LOGW(TAG, "VESC link is now %s", mode_name(mode));
}

vesc_link_mode_t vesc_link_get_mode(void)
{
    return s_mode;
}

bool vesc_link_is_up(void)
{
    const vesc_link_ops_t *ops = active_ops();
    if (ops) return ops->is_up && ops->is_up();
    return comm_can_is_running();
}

void vesc_link_send(uint8_t target, const uint8_t *data, unsigned int len,
                    uint8_t send_mode)
{
    const vesc_link_ops_t *ops = active_ops();
    if (ops) {
        if (ops->send) ops->send(target, data, len, send_mode);
        return;
    }
    comm_can_send_buffer(target, data, len, send_mode);
}

void vesc_link_send_from_phone(uint8_t target, const uint8_t *data,
                               unsigned int len, uint8_t send_mode)
{
    /* Before anything else: while the phone is talking, the dashboard must
     * yield the link (see vesc_link_poll_ms). Both transports honour it, and
     * doing it here also covers a request that is only being queued. */
    vesc_link_bridge_note_traffic();

    const vesc_link_ops_t *ops = active_ops();
    if (ops) {
        if (ops->send_from_phone) {
            ops->send_from_phone(target, data, len, send_mode);
        } else if (ops->send) {
            ops->send(target, data, len, send_mode);
        }
        return;
    }
    comm_can_send_buffer_from_phone(target, data, len, send_mode,
                                    CAN_SYNC_TIMEOUT_MS);
}

void vesc_link_send_sync(uint8_t target, const uint8_t *data, unsigned int len,
                         uint8_t send_mode, uint32_t timeout_ms)
{
    const vesc_link_ops_t *ops = active_ops();
    if (ops) {
        if (ops->send_sync) {
            ops->send_sync(target, data, len, send_mode, timeout_ms);
        }
        return;
    }
    comm_can_send_buffer_sync(target, data, len, send_mode, timeout_ms);
}

uint8_t vesc_link_reply_id(void)
{
    if (s_mode == VESC_LINK_MODE_BLE) return VESC_LINK_REPLY_ID_BLE;
    if (s_mode == VESC_LINK_MODE_USB) return VESC_LINK_REPLY_ID_USB;
    return comm_can_get_local_id();
}

uint32_t vesc_link_sync_timeout_ms(void)
{
    if (s_mode == VESC_LINK_MODE_BLE) return CONFIG_VESC_BLE_SYNC_TIMEOUT_MS;
#ifdef CONFIG_VESC_USB_SYNC_TIMEOUT_MS
    if (s_mode == VESC_LINK_MODE_USB) return CONFIG_VESC_USB_SYNC_TIMEOUT_MS;
#endif
    return CAN_SYNC_TIMEOUT_MS;
}

uint32_t vesc_link_scale_ms(uint32_t base_ms)
{
    if (s_mode != VESC_LINK_MODE_BLE) return base_ms;
    return (base_ms * (uint32_t)CONFIG_VESC_BLE_INTERVAL_PCT) / 100u;
}

/* How long one phone request keeps the dashboard's polls at their floor. VESC
 * Tool's realtime page polls continuously, so this only needs to bridge the
 * gaps between its requests; a config page that stops asking for a couple of
 * seconds hands the link back to the dashboard. */
#define BRIDGE_ACTIVE_HOLD_MS 2000u
/* Slowest the dashboard polls while the bridge is in use. */
#define BRIDGE_POLL_FLOOR_MS  1000u

static volatile uint32_t s_bridge_last_ms;
static volatile bool     s_bridge_seen;

void vesc_link_bridge_note_traffic(void)
{
    s_bridge_last_ms = (uint32_t)(esp_timer_get_time() / 1000);
    s_bridge_seen    = true;                 /* publish after the stamp */
}

bool vesc_link_bridge_active(void)
{
    if (!s_bridge_seen) return false;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    return (uint32_t)(now - s_bridge_last_ms) < BRIDGE_ACTIVE_HOLD_MS;
}

uint32_t vesc_link_poll_ms(uint32_t base_ms)
{
    uint32_t ms = vesc_link_scale_ms(base_ms);
    if (ms < BRIDGE_POLL_FLOOR_MS && vesc_link_bridge_active()) {
        ms = BRIDGE_POLL_FLOOR_MS;
    }
    return ms;
}

uint8_t vesc_link_reply_prefix(const uint8_t *data, unsigned int len,
                               uint8_t out[VESC_LINK_REPLY_PREFIX_MAX])
{
    if (!data || !out || len == 0) return 0;

    const uint8_t *req  = data;
    unsigned int   rlen = len;

    /* VESC Tool addresses nodes itself after its CAN scan; the adapter strips
     * the wrapper on the way back, so match against the inner request. */
    if (rlen >= 3 && req[0] == COMM_FORWARD_CAN) {
        req  += 2;
        rlen -= 2;
    }
    if (rlen == 0) return 0;

    unsigned int n = 1;
    if ((req[0] == COMM_GET_VALUES_SELECTIVE ||
         req[0] == COMM_GET_VALUES_SETUP_SELECTIVE) && rlen >= 5) {
        n = 5;                       /* command + the mask it must echo */
    }
    if (n > rlen) n = rlen;
    memcpy(out, req, n);
    return (uint8_t)n;
}

bool vesc_link_reply_matches(const uint8_t *reply, unsigned int len,
                             const uint8_t *prefix, uint8_t plen)
{
    if (!reply || !prefix || plen == 0 || len == 0) return false;
    unsigned int n = (plen < len) ? plen : len;
    return memcmp(reply, prefix, n) == 0;
}

void vesc_link_set_packet_handler(vesc_link_packet_handler_t handler)
{
    s_handler = handler;
    /* The CAN decode task keeps its own hook; route it through here so both
     * transports land on the same fan-out. */
    comm_can_set_packet_handler(vesc_link_deliver);
}

void vesc_link_deliver_tagged(const uint8_t *data, unsigned int len,
                              bool reply_for_phone)
{
    bool prev = s_reply_for_phone;
    s_reply_for_phone = reply_for_phone;
    if (s_handler) s_handler(data, len);
    s_reply_for_phone = prev;
}

void vesc_link_deliver(const uint8_t *data, unsigned int len)
{
    bool for_phone = false;
    /* On CAN the decode task knows which request the answer belongs to; on
     * BLE/USB the backend calls vesc_link_deliver_tagged() directly. */
    if (s_mode == VESC_LINK_MODE_CAN) {
        for_phone = comm_can_take_reply_from_bridge();
    }
    vesc_link_deliver_tagged(data, len, for_phone);
}

bool vesc_link_reply_for_phone(void)
{
    return s_reply_for_phone;
}

bool vesc_link_health_text(char *buf, size_t n)
{
    if (!buf || n == 0) return false;

    const vesc_link_ops_t *ops = active_ops();
    if (ops) {
        if (ops->health_text) return ops->health_text(buf, n);
        snprintf(buf, n, "%s: not ready", mode_name(s_mode));
        return true;
    }

    uint32_t err = 0, rec = 0;
    if (!comm_can_get_bus_health(&err, &rec)) {
        snprintf(buf, n, "CAN errors: (bus down)");
        return true;
    }
    if (rec) {
        snprintf(buf, n, "CAN errors: %lu\nBus-off recoveries: %lu",
                 (unsigned long)err, (unsigned long)rec);
    } else {
        snprintf(buf, n, "CAN errors: %lu", (unsigned long)err);
    }
    return true;
}
