#pragma once

#include <stdbool.h>

#include "aa_tls.h"
#include "esp_err.h"

/* Post-auth message loop. Reads encrypted control-channel messages from the
 * peer, decrypts them, dispatches: ServiceDiscoveryRequest, ChannelOpenRequest,
 * PingRequest, etc. Replies via TLS-encrypted bulk frames.
 *
 * Blocks until the peer closes or an error occurs. The TLS context must be
 * already past handshake (i.e. passed through aa_handshake_run successfully). */
esp_err_t aa_service_run(int sock, aa_tls_t *tls);

/* True when the session that aa_service_run last returned from was ended by
 * the phone on purpose — it sent ShutdownRequest (ByeBye) before closing.
 * A plain FIN / RST / dead link without that message is a LOST session as
 * far as reconnect policy goes, even though the socket side looks "clean". */
bool aa_service_peer_requested_shutdown(void);

/* Politely end the active Android Auto session from the head unit side:
 * sends ShutdownRequest (QUIT) to the phone and shuts down the TCP socket. */
void aa_service_request_disconnect(void);

/* Multi-touch pointer for AAP InputEventIndication (channel 1). */
typedef struct {
    uint16_t x;
    uint16_t y;
    uint8_t  id;
} aa_touch_pt_t;

/* Send a single- or multi-finger AAP TouchEvent (actions: 0=PRESS, 1=RELEASE,
 * 2=DRAG, 5=POINTER_DOWN, 6=POINTER_UP). Coordinates are in 800x480 frame space. */
esp_err_t aa_service_send_multitouch(uint64_t timestamp_us,
                                     uint32_t action,
                                     uint32_t action_index,
                                     const aa_touch_pt_t *pts,
                                     size_t count);
