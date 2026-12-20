/* Navigator screen — the map the head unit composes itself from tiles the
 * phone forwards over BLE (see ble_nav.c) or from an NVT1 vector package on
 * the microSD card (see nav_vector.c).
 *
 * The panel shows an RGB565 framebuffer through a single lv_img. A PNG tile
 * is decoded on arrival; a vector tile is rasterized into the same cache. The
 * compositor then blits or rotates the tiles, draws the route and the rider,
 * and publishes upright names that this file puts in ordinary LVGL labels.
 * Keeping the picture as an lv_img is what lets the notification toast, the
 * 3-finger gesture and every other LVGL citizen work exactly as they do over
 * the dashboard, which a direct-to-panel blit would bypass.
 *
 * Buffers: two 800x480 RGB565 in PSRAM, front (what lv_img points at) and
 * back (what the BLE worker fills). The worker asks for the back buffer, and
 * gets NULL while a committed frame is still waiting to be shown or while
 * LVGL may still be reading it — a single-producer / single-consumer swap
 * with no lock in the DMA path. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "lvgl.h"
#include "nav_style.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The panel the screen was written against, and the fallback until LVGL has
 * been asked. The live size is nav_screen_width/height — a board with a
 * different panel (the 480x480 S3) sizes its framebuffers and its map from
 * those, not from these. */
#define NAV_SCREEN_W 800
#define NAV_SCREEN_H 480

/* Build the screen and its framebuffers. Takes the LVGL lock itself; call
 * after ui_mode_init(), from a task that does not already hold it. */
esp_err_t nav_screen_init(void);

/* The screen object for ui_mode_set to load. NULL before a successful init. */
lv_obj_t *nav_screen_get(void);

/* The panel, as LVGL reports it. Valid after nav_screen_init; before that
 * they answer NAV_SCREEN_W/H. This is what the map is composed at. */
int nav_screen_width(void);
int nav_screen_height(void);

/* Back framebuffer to decode/scale the next frame into (NAV_SCREEN_W *
 * NAV_SCREEN_H * 2 bytes, cache-line aligned), or NULL when the previous
 * frame has not been shown yet — the caller should drop the frame and say so.
 * BLE worker task only. */
uint16_t *nav_screen_back_buffer(void);
size_t    nav_screen_back_buffer_bytes(void);

/* The back buffer now holds a complete frame; show it on the next LVGL tick.
 * BLE worker task only. */
void nav_screen_commit(void);

/* LVGL monitor callback, after it has finished reading map image pixels. */
void nav_screen_refresh_complete(void);

/* Whether the Navigator screen is the one the rider is looking at. Set by
 * ui_mode_set; read by the BLE side to tell the phone whether to stream. */
void nav_screen_set_active(bool active);
bool nav_screen_active(void);

/* Brief activity badge. Text must be a string literal; safe from any task. */
void nav_screen_set_activity(const char *text);
void nav_screen_position_received(void);
void nav_screen_set_map_coverage(int have, int wanted);

/* Called when the rider has picked somewhere to go — today by typing an
 * address or coordinates and choosing a result. Tapping the map used to do it
 * too; it was in the way of moving the map and a pocket could trigger it.
 * Runs on the LVGL task, so the handler must only enqueue. */
typedef void (*nav_screen_dest_cb_t)(int32_t lat_e7, int32_t lon_e7);
void nav_screen_set_dest_cb(nav_screen_dest_cb_t cb);

/* The rider dragged the map away from their own position, or pressed the
 * button that puts it back. The phone has to hear about it: it sends tiles
 * for the ground around the rider, and a dragged view would otherwise run out
 * of map at the edge of whatever had already been sent. `following` true
 * means back on the rider and the coordinates mean nothing. Runs on the LVGL
 * task, so the handler must only enqueue. */
typedef void (*nav_screen_look_cb_t)(bool following, int32_t lat_e7,
                                     int32_t lon_e7);
void nav_screen_set_look_cb(nav_screen_look_cb_t cb);

/* Somewhere the phone found for a typed query. Names come from the offline
 * search index the phone downloaded with its map, so this works with no
 * signal — which is the point of having it on the panel at all. */
#define NAV_SEARCH_MAX   6
#define NAV_SEARCH_NAME  56
typedef struct {
    int32_t lat_e7, lon_e7;         /* the wire's units, no conversion needed */
    char    name[NAV_SEARCH_NAME];  /* UTF-8, NUL-terminated */
} nav_search_hit_t;

/* Show what the phone found (n == 0 means "nothing"), or clear the list. */
void nav_screen_set_results(const nav_search_hit_t *hits, size_t n);

/* The rider typed something to look for. Runs on the LVGL task, so the
 * handler must only enqueue. */
typedef void (*nav_screen_search_cb_t)(const char *query);
void nav_screen_set_search_cb(nav_screen_search_cb_t cb);

/* The rider's zoom buttons. Called with the clamped tile zoom and the
 * button direction (+1 zoom in, -1 zoom out). */
typedef void (*nav_screen_zoom_cb_t)(uint8_t zoom, int8_t delta);
void nav_screen_set_zoom_cb(nav_screen_zoom_cb_t cb);

/* The rider dragged the map on the touchscreen; dx/dy are panel pixels. */
typedef void (*nav_screen_pan_cb_t)(int16_t dx, int16_t dy);
void nav_screen_set_pan_cb(nav_screen_pan_cb_t cb);

/* The rider pressed the rotate button: -1 means "follow GPS" (heading-up),
 * 0 means the original north-up view. The map changes at once; the callback
 * only asks the worker for a fresh frame. */
typedef void (*nav_screen_heading_cb_t)(int degrees);
void nav_screen_set_heading_cb(nav_screen_heading_cb_t cb);

/* Map style (PopkaMaps' Neon Blue / Roadster / the original Organic Maps
 * light). The palette itself lives in nav_style.c; this part also restyles
 * the LVGL HUD on its next tick and calls the style callback so the worker
 * can drop its vector tiles and draw the map again. Safe from any task. */
typedef void (*nav_screen_style_cb_t)(void);
void nav_screen_set_style_cb(nav_screen_style_cb_t cb);
bool nav_screen_set_style(nav_style_t style);
nav_style_t nav_screen_next_style(void);
nav_style_t nav_screen_style(void);

/* Link/stream state, for the placeholder text. */
void nav_screen_set_phone(bool connected);
void nav_screen_set_streaming(bool streaming);

/* The phone's own battery percentage and whether it is charging. Safe from
 * any task: the value is drawn on the next LVGL tick. */
void nav_screen_set_phone_battery(int percent, bool charging);

/* Frames actually shown, and how long ago the last one was — diagnostics for
 * the `navstat` debug command. */
uint32_t nav_screen_frames_shown(void);
int64_t  nav_screen_last_frame_us(void);

#ifdef __cplusplus
}
#endif
