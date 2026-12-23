/* VESC protocol over USB host CDC-ACM (the VESC's own USB VCP port).
 *
 * The display is the USB host: it installs the IDF USB Host Library and the
 * CDC-ACM class driver, opens the first CDC-ACM device it sees, sets the line
 * coding to 115200 8N1, raises DTR/RTS and then speaks the same framed VESC
 * protocol as the BLE backend (START/LEN/PAYLOAD/CRC16/END).
 *
 * The controller's USB port is a direct point-to-point link, so payloads go
 * out unwrapped (no COMM_FORWARD_CAN). Serialisation is still one request in
 * flight at a time, because VESC replies carry no request id; the TX task owns
 * the wait and releases the poll caller when the reply has been delivered.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool     started;       /* USB mode selected */
    bool     connected;     /* CDC-ACM device opened and ready */
    uint32_t reconnects;    /* link drops since boot */
    uint32_t timeouts;      /* requests that never got an answer */
    uint32_t last_rt_ms;    /* last completed round trip, 0 = none yet */
    uint32_t requests;      /* frames written to the VCP */
    uint32_t replies;       /* answers that came back */
} vesc_usb_telem_t;

/* Create the TX/RX/connection tasks and register the USB backend with
 * vesc_link. Does not touch the USB hardware until vesc_usb_link_start(). */
void vesc_usb_link_init(void);

/* Open (or close) the USB VCP link. Called when the VESC link setting changes
 * and once at boot when USB is the stored mode. */
void vesc_usb_link_start(void);
void vesc_usb_link_stop(void);

void vesc_usb_link_get_telem(vesc_usb_telem_t *out);

#ifdef __cplusplus
}
#endif
