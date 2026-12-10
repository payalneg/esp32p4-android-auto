/* Navigator data from the phone over BLE.
 *
 * The phone owns GPS, routing and manoeuvres. It used to render the map and
 * send a JPEG; it now either forwards the raster tiles it already holds or,
 * when the head unit says it has an NVT1 package on its microSD card, sends
 * only the position, the route and the turn. The head unit composes the
 * picture in nav_map.c and shows it through nav_screen.c.
 *
 * Lives on the NotifBridge GATT service (notif_bridge.c owns the chars and
 * routes writes here):
 *   NAV-CTRL CHR 7B4E4F00-...-000B  WRITE | NOTIFY  (phone<->P4 control)
 *   NAV-DATA CHR 7B4E4F00-...-000C  WRITE_NO_RSP    (phone->P4 tile bytes)
 *
 * Wire protocol (mirror flutter-application/lib/ble/nav_stream.dart):
 *
 *   CTRL write (phone -> P4):
 *     0x01 FRAME_BEGIN : [op][u16 w][u16 h][u32 len][u16 seq]   (11 bytes)
 *     0x02 FRAME_END   : [op][u16 seq]                          (3 bytes)
 *     0x03 STOP        : [op]        the app stopped streaming
 *     0x04 HELLO       : [op]        please send STATE
 *     0x05 TILE_BEGIN  : [op][u8 fmt][u8 z][u32 x][u32 y][u32 len][u16 seq]
 *     0x06 TILE_END    : [op][u16 seq]
 *     0x07 VIEW        : [op][i32 lat_e7][i32 lon_e7][u8 zoom][u16 heading]
 *                        [u16 speed_cm_s]
 *     0x08 ROUTE_BEGIN : [op][u16 points][u16 seq]   then DATA carries
 *                        points x [i32 lat_e7][i32 lon_e7]. **points = 0
 *                        clears the route** — no DATA follows, and the line
 *                        and the manoeuvre plate come off the screen.
 *                        Optional sixth byte = 1 selects typed points:
 *                        [i32 lat][i32 lon][u8 outgoing_type], where type is
 *                        0 road, 1 cycleway, 2 footway, 3 other. Send this
 *                        only if STATE mode bit2 advertises support.
 *     0x09 ROUTE_END   : [op][u16 seq]
 *     0x0A GUIDE       : [op][u8 turn][u16 dist_m][u32 remaining_m]
 *                        [u16 remaining_s][u8 flags]  (bit0 = off route)
 *     0x0B FOUND_BEGIN : [op][u8 count][u16 bytes][u16 seq] — answers a
 *                        SEARCH. Then DATA carries `count` entries, each
 *                        [i32 lat_e7][i32 lon_e7][u8 name_len][name…] in
 *                        UTF-8. count = 0 means "nothing found" and carries
 *                        no body.
 *     0x0C FOUND_END   : [op][u16 seq]
 *     0x12 PHONE_BATT  : [op][u8 percent][u8 flags] �?" the phone's own
 *                        charge, drawn in the navigator HUD; flags bit0 set
 *                        while it charges.
 *
 *   CTRL notify (P4 -> phone), 6-byte frame [u8 status][u8 a][u16 b][u16 c] LE:
 *     0x10 STATE      a = ui mode (bit0 navigator screen is live, bit1 the
 *                         map ground is on the microSD card)
 *                         bit2 = typed route points supported
 *                     b = 1 while the rider is looking at it
 *                     c = largest DATA write we accept
 *     0x11 FRAME_ACK  a = result (NAV_ACK_*), b = seq, c = decode+scale ms
 *     0x12 TILE_ACK   a = result (NAV_ACK_*), b = seq, c = decode ms
 *     0x13 DEST       [u8 status][i32 lat_e7][i32 lon_e7] — nine bytes, not
 *                     the usual six: the rider picked somewhere to go by
 *                     tapping the head unit's own map. The phone routes to it
 *                     and starts guiding.
 *     0x14 DROPPED    [u8 status][u8 z][i32 x][i32 y] — ten bytes; a tile was
 *                     evicted to make room. The phone forgets it has sent it,
 *                     so the ground can be filled again.
 *     0x15 ZOOM       a = the zoom level the rider chose with the buttons on
 *                     the panel. The phone sends tiles (and VIEW) at that
 *                     level from then on; the head unit has already changed
 *                     what it draws.
 *     0x18 LOOK       [u8 status][u8 away][i32 lat_e7][i32 lon_e7] — ten
 *                     bytes; the rider dragged the head unit's map. away = 1
 *                     means it is no longer centred on them and the phone
 *                     should send tiles for the position that follows;
 *                     away = 0 means back on the rider and the coordinates
 *                     mean nothing. Without this the phone keeps fetching
 *                     around the rider and a dragged view runs out of ground
 *                     at the edge of what it had already sent.
 *     0x19 SOURCE     a = 1 when the head unit has an NVT1 package on the
 *                     microSD card, b = its lowest zoom, c = its highest.
 *                     The phone then sends VIEW/ROUTE/GUIDE and no PNG tiles:
 *                     the ground is already on the card. Absent (or a = 0)
 *                     means the old tile path.
 *     0x17 EMPTY      the tile store holds nothing — sent alongside STATE, so
 *                     a phone reconnecting to a rebooted head unit knows that
 *                     everything it sent before is gone and starts again.
 *                     (DROPPED covers losing tiles one at a time.)
 *     0x16 SEARCH     [u8 status][u8 len][len bytes UTF-8] — what the rider
 *                     typed on the panel's keyboard. The phone looks it up
 *                     in the offline index that came with its map (so this
 *                     works with no signal) and answers with FOUND_BEGIN.
 *                     Picking a result comes back as an ordinary DEST.
 *
 *   DATA write (phone -> P4): raw bytes of whatever BEGIN opened — a picture
 *   for FRAME_BEGIN, a map tile for TILE_BEGIN.
 *
 * Two ways to put a map on the screen, then. The picture path (FRAME_*) has
 * the phone render everything and send it; simple, but every change costs a
 * whole JPEG and it stops the moment the phone's screen goes dark. The tile
 * path (TILE_*, VIEW) sends the tiles the phone already downloaded, once
 * each, and then only says where the rider is — a few tens of bytes a second,
 * with the head unit redrawing from memory as often as it likes. The tile
 * path is the one that keeps working with the phone in a pocket.
 *
 * Pacing is one frame in flight: the app waits for FRAME_ACK before starting
 * the next frame, so a single staging buffer is enough and a slow decode
 * throttles the sender instead of queueing up stale pictures. The app also
 * skips frames whose pixels did not change, so a parked bike costs no air
 * time at all.
 *
 * The JPEG must be baseline **yuv420**: the P4 decoder hardwires a
 * YUV420->RGB565 colour conversion for RGB565 output and turns 4:4:4 input
 * into chroma mush (same constraint as the animated boot splash). Width and
 * height must be multiples of 16 and keep the panel's 5:3 aspect, because the
 * PPA scales the picture to 800x480 without letterboxing. */
#pragma once

#include "sdkconfig.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Largest DATA write the receive path accepts (MTU 512 - 3 ATT header) —
 * notif_bridge's flatten buffer is sized from this, and STATE advertises it. */
#define BLE_NAV_MAX_DATA 509

/* Longest query the panel's keyboard sends. A street name plus a number fits
 * comfortably; the notify that carries it is [status][len][text]. */
#define NAV_SEARCH_QUERY 64

/* Biggest JPEG we will stage. A 800x480 q80 photo-ish frame is well under
 * 100 KB; anything larger is a bug or a hostile peer. */
#define BLE_NAV_MAX_FRAME (96 * 1024)

/* FRAME_ACK results. */
#define NAV_ACK_OK        0
#define NAV_ACK_BAD_PARAM 1   /* size / aspect / length out of contract */
#define NAV_ACK_TRUNCATED 2   /* fewer (or more) bytes than BEGIN promised */
#define NAV_ACK_DECODE    3   /* the hardware decoder rejected the JPEG */
#define NAV_ACK_BUSY      4   /* previous frame still on its way to the panel */
#define NAV_ACK_HIDDEN    5   /* navigator screen is not the live screen */

void ble_nav_init(void);

/* Tell the phone the current mode / visibility. Safe from any task — the
 * notify itself happens on the worker. */
void ble_nav_notify_state(void);

/* Diagnostics for the `navstat` debug command. */
typedef struct {
    bool     streaming;
    /* Tile path — the only path. */
    uint32_t tiles_ok;
    uint32_t tiles_failed;
    uint32_t tile_last_bytes;
    uint32_t tile_last_ms;
    uint32_t vector_ok;     /* vector tiles rasterized */
    uint32_t vector_last_ms;/* cost of the last rasterization */
    int      last_labels;   /* names placed on the last frame */
    uint32_t views;
    uint32_t renders;
    uint32_t render_last_ms;
    uint32_t compose_us;    /* the map itself */
    uint32_t msync_us;      /* pushing the frame out of the cache */
    int      last_have;     /* tiles present for the last composed view */
    int      last_wanted;
    uint32_t stack_free;    /* worker stack high-water mark, bytes */
} ble_nav_stats_t;
void ble_nav_get_stats(ble_nav_stats_t *out);

/* ---- notif_bridge wiring ---- */
void ble_nav_set_link(uint16_t conn_handle, uint16_t ctrl_val_handle);
void ble_nav_on_disconnect(void);

/* ---- routed from notif_bridge access_cb (NimBLE host task) ---- */
void ble_nav_ctrl_write(const uint8_t *data, uint16_t len);
void ble_nav_data_write(const uint8_t *data, uint16_t len);

#ifdef __cplusplus
}
#endif
