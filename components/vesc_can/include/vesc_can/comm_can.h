/*
    Copyright 2022 Benjamin Vedder benjamin@vedder.se
    Adapted from VESC firmware (GPL-3.0).

    Thin VESC-CAN layer on top of ESP-IDF TWAI. Brings up the TWAI
    driver, runs an RX-decode task, exposes packet send / handler
    register API, and stores the periodic STATUS_* frames keyed by
    controller ID.
*/

#pragma once

#include "esp_err.h"
#include "vesc_can/vesc_datatypes.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAN_STATUS_MSGS_TO_STORE 10
#define CAN_FRAME_LOG_SIZE       64

typedef struct {
    uint32_t ms;        /* esp_timer uptime when the frame was seen */
    uint32_t id;        /* arbitration id (extended for VESC-CAN) */
    uint8_t  dlc;
    bool     tx;        /* true = sent by us, false = received */
    bool     extd;
    bool     rtr;
    uint8_t  data[8];
} can_frame_t;

/* Live TWAI health snapshot for the debug screen. twai_state is 0 = stopped,
 * 1 = running, 2 = bus-off, 3 = recovering (values of twai_state_t). */
typedef struct {
    bool     running;         /* driver installed and started */
    uint8_t  state;           /* twai_state_t */
    uint8_t  controller_id;
    uint16_t speed_kbps;
    uint32_t bus_errors;
    uint32_t recoveries;
    uint32_t tx_error_counter;
    uint32_t rx_error_counter;
    uint32_t tx_failed;
    uint32_t arb_lost;
    uint32_t rx_missed;
    uint32_t rx_overrun;
    uint32_t rx_frames;
    uint32_t tx_frames;
} can_bus_stats_t;

/* Init / teardown */
esp_err_t comm_can_start(int pin_tx, int pin_rx,
                         uint8_t controller_id, int can_speed_kbps);
void      comm_can_stop(void);
esp_err_t comm_can_reinit(uint8_t controller_id, int can_speed_kbps);

/* True while the TWAI driver is installed and started, i.e. a send would
 * actually go out. Cheap enough to call at poll rate (a flag read), unlike
 * comm_can_get_bus_health which queries the driver. */
bool comm_can_is_running(void);

/* Raw transmit (extended ID). */
void comm_can_transmit_eid(uint32_t id, const uint8_t *data, uint8_t len);

/* This node's own VESC-CAN controller ID (the sender ID embedded in every
 * comm_can_send_buffer frame). Useful when a remote needs to address a reply
 * back to us at the application layer — e.g. a LISP (send-data … 2 id). */
uint8_t comm_can_get_local_id(void);

/* Send a VESC-protocol payload to a node, fragmenting if >6 bytes.
 * `send` selects the response routing: 0 = wait + reply via CAN, 1 =
 * reply over UART, 3 = no reply expected. The display polls with 0. */
void comm_can_send_buffer(uint8_t controller_id, const uint8_t *data,
                          unsigned int len, uint8_t send);

/* Like comm_can_send_buffer, but blocks (up to reply_timeout_ms) until the
 * VESC's reply has been reassembled and delivered. Use for continuous CAN
 * polls so two multi-frame replies from the same node can't interleave in the
 * shared per-id reassembly buffer (which corrupts both → PROCESS_RX_BUFFER CRC
 * mismatch). The continuous polls live on one task (vesc_rt_data's rt_task)
 * and take turns through an internal request lock, which the phone bridge's
 * requests also take — see comm_can_send_buffer_from_phone(). Use `send`=0. */
void comm_can_send_buffer_sync(uint8_t controller_id, const uint8_t *data,
                               unsigned int len, uint8_t send,
                               uint32_t reply_timeout_ms);

/* Send a request that came from the phone-side NUS bridge (VESC Tool talking
 * through this display), and hold the request lock until its answer is back.
 *
 * Why the wait: a reply longer than 6 bytes is reassembled in a buffer keyed
 * by the *sender* id only, so a bridge request fired while a dashboard poll
 * is still streaming takes both replies down on the PROCESS_RX_BUFFER CRC.
 * Sharing the poll rail makes the two conversations take turns instead.
 *
 * Unlike comm_can_send_buffer_sync this may be called from the NimBLE host
 * task: the answer arrives on the CAN process task, so the bounded wait here
 * (reply_timeout_ms) cannot deadlock. A command that has no answer at all
 * (COMM_ALIVE, the SET_* family) simply costs the timeout once. */
void comm_can_send_buffer_from_phone(uint8_t controller_id, const uint8_t *data,
                                     unsigned int len, uint8_t send,
                                     uint32_t reply_timeout_ms);

/* One-shot for the packet handler: true when the payload being delivered right
 * now is the answer to the request comm_can_send_buffer_from_phone() sent.
 * The bridge uses it to forward that answer back to the phone and to drop the
 * dashboard's own poll replies, which the phone never asked for. Only valid
 * inside the handler — decode_msg clears it as soon as the handler returns. */
bool comm_can_take_reply_from_bridge(void);

bool comm_can_ping(uint8_t controller_id, HW_TYPE *hw_type);

/* Scan probes used by can_scan.c. They are only meaningful while the caller
 * owns the TWAI driver (the scan task suspends the pollers first).
 *
 * comm_can_scan_ping sends a single-shot CAN_PACKET_PING to `controller_id`
 * and waits up to timeout_ms for a PONG. On success it reports which node
 * answered (responder_id) and the HW_TYPE in the PONG payload.
 *
 * comm_can_scan_fw sends COMM_FW_VERSION to `controller_id` and parses the
 * reply's firmware major/minor and NUL-terminated hardware name (e.g.
 * "VESC 6 MkVI"). The reply is consumed here and not forwarded to the normal
 * packet handler. */
bool comm_can_scan_ping(uint8_t controller_id, uint8_t *responder_id,
                        HW_TYPE *hw_type, uint32_t timeout_ms);
bool comm_can_scan_fw(uint8_t controller_id, uint32_t timeout_ms,
                      uint8_t *major, uint8_t *minor,
                      char *name, size_t name_sz);

/* Bus error/recovery counters and TWAI state for the CAN debug screen.
 * Returns false when the driver is not installed. */
bool comm_can_get_stats(can_bus_stats_t *out);

/* Copy up to `max` newest logged frames in chronological order (oldest first)
 * into `out`. Returns the number copied. The log is a ring of the last
 * CAN_FRAME_LOG_SIZE frames; every TX frame (comm_can_transmit_eid) and every
 * RX frame (including standard and remote frames) is recorded with a
 * microsecond/ms timestamp. Safe to call from the LVGL task. */
size_t comm_can_log_read(can_frame_t *out, size_t max);

/* Live TWAI health snapshot for the Settings screen. bus_err is the driver's
 * cumulative bus-error counter since comm_can_start, recoveries the number of
 * completed bus-off recoveries (see can_health_check). Any pointer may be
 * NULL; returns false (and zeroes the outputs) when the driver is not up. */
bool comm_can_get_bus_health(uint32_t *bus_err, uint32_t *recoveries);

/* Convenience setters (translated to fragments+forward-CAN if needed). */
void comm_can_set_duty(uint8_t controller_id, float duty);
void comm_can_set_current(uint8_t controller_id, float current);
void comm_can_set_current_brake(uint8_t controller_id, float current);
void comm_can_set_rpm(uint8_t controller_id, float rpm);

/* Latest periodic STATUS_* frame for a given controller, or NULL. */
can_status_msg   *comm_can_get_status_msg_id(int id);
can_status_msg_2 *comm_can_get_status_msg_2_id(int id);
can_status_msg_3 *comm_can_get_status_msg_3_id(int id);
can_status_msg_4 *comm_can_get_status_msg_4_id(int id);
can_status_msg_5 *comm_can_get_status_msg_5_id(int id);
can_status_msg_6 *comm_can_get_status_msg_6_id(int id);

/* Hook for reassembled VESC packets (PROCESS_RX_BUFFER /
 * PROCESS_SHORT_BUFFER). The handler runs on the CAN process task
 * — keep it short and don't take blocking locks held by the CAN
 * task itself. */
typedef void (*can_packet_handler_t)(const uint8_t *data, unsigned int len);
void comm_can_set_packet_handler(can_packet_handler_t handler);

/* Identity answered to a COMM_FW_VERSION request arriving over CAN.
 *
 * VESC Tool's CAN scan pings the bus, then asks every node that answered for
 * its firmware version; a node that stays silent is listed as "Unknown". We
 * answer that one request (nothing else is served — this is not a VESC) so the
 * head unit shows up by name next to the motor controllers.
 *
 * `hw_name` is copied (truncated to 31 chars). `uuid` may be NULL, in which
 * case the 12 UUID bytes are zeroed; pass something stable and unique per
 * device (the WiFi MAC works) so VESC Tool can tell two units apart. */
void comm_can_set_fw_info(const char *hw_name, uint8_t major, uint8_t minor,
                          const uint8_t *uuid, unsigned int uuid_len);

#ifdef __cplusplus
}
#endif
