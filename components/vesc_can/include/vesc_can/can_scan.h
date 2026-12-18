/*
    Copyright 2026 ESP32-P4 Android Auto / VESC Display (GPL-3.0).

    CAN bus device scanner. Sweeps the standard bitrates (125/250/500/1000
    kbps) and every controller id (1..254) with VESC's CAN_PACKET_PING, then
    asks each node that answered for its COMM_FW_VERSION so the result list
    can show the hardware name and firmware version (the same identity VESC
    Tool's "Scan CAN bus" shows).

    The scan runs on its own task because every speed change tears the TWAI
    driver down and reinstalls it; the polling task is suspended for the
    duration and the previously selected bitrate is restored before the task
    exits (even when the scan is cancelled from the UI).
*/

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAN_SCAN_MAX_DEVICES 16
#define CAN_SCAN_NAME_LEN    32

typedef struct {
    uint8_t  id;          /* CAN controller id 1..254 */
    uint8_t  hw_type;     /* HW_TYPE_* from the PONG */
    bool     has_fw;      /* COMM_FW_VERSION answered */
    uint8_t  fw_major;
    uint8_t  fw_minor;
    uint16_t kbps;        /* bitrate this node answered on */
    char     name[CAN_SCAN_NAME_LEN]; /* hardware name or hw-type fallback */
} can_scan_device_t;

typedef struct {
    bool     running;       /* scan task is active */
    bool     done;          /* a scan has finished since the last start */
    bool     cancelled;     /* ...and it was stopped before completing */
    uint16_t speed_kbps;    /* bitrate currently being swept */
    uint16_t progress;      /* ids visited in the current speed (0..254) */
    uint16_t total_ids;     /* 254 */
    uint8_t  devices;       /* number of entries in dev[] */
    can_scan_device_t dev[CAN_SCAN_MAX_DEVICES];
} can_scan_status_t;

/* Start a scan in the background. restore_kbps is the bus speed to bring the
 * driver back up on when the scan ends (normally the current setting).
 * Returns false when a scan is already running, the link is not in CAN mode,
 * or the TWAI driver is not up. */
bool can_scan_start(uint16_t restore_kbps);

/* Request cancellation. The task restores the bus speed and exits shortly. */
void can_scan_stop(void);

/* Request cancellation and wait (bounded) until the scan task has restored
 * the driver and exited. Used before applying a conflicting settings change
 * from the LVGL task. */
void can_scan_stop_wait(void);

bool can_scan_is_running(void);

/* Snapshot of the scan state and discovered devices. Safe from any task. */
void can_scan_get_status(can_scan_status_t *out);

#ifdef __cplusplus
}
#endif
