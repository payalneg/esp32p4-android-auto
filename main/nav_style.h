/* Navigator map styles, borrowed from PopkaMaps (PopkaStudio 3.10).
 *
 * The map has three looks, settable from the panel's STYLE button (or the
 * `navstyle` console command) and kept in NVS:
 *
 *   classic  - the original Organic Maps Light palette;
 *   neon     - PopkaMaps' "Neon Blue": navy ground, glowing blue streets,
 *              a lime route and cyan HUD accents on near-black plates;
 *   roadster - PopkaMaps' "Roadster" theme: black ground, red streets, a
 *              white-hot route in a red glow and sharp red-outlined plates.
 *
 * Both the vector tile rasterizer (nav_vector.c) and the compositor / HUD
 * (nav_map.c, nav_route.c, nav_screen.c) read the palette here. Vector tiles
 * are rasterized in the current style, so changing style drops the cached
 * vector tiles and lets the card fill them in again; PNG tiles sent by the
 * phone cannot be re-decoded in another palette and keep their old ground
 * (the HUD, route, labels and missing-tile background still follow). */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NAV_STYLE_CLASSIC = 0,
    NAV_STYLE_NEON,
    NAV_STYLE_ROADSTER,
    NAV_STYLE_COUNT,
} nav_style_t;

/* RGB565 map colours and 0xRRGGBB HUD colours for one look. */
typedef struct {
    /* map ground, areas and linear features (RGB565) */
    uint16_t land;          /* tile background */
    uint16_t bg;            /* missing tile / no view yet */
    uint16_t water, water_edge;
    uint16_t green;
    uint16_t building, building_edge;
    uint16_t rail, tram;
    uint16_t road_fill[7];
    uint16_t road_casing[7];

    /* rider marker / arrow (RGB565) */
    uint16_t marker_fill, marker_ring;

    /* route line, by segment type 0 road, 1 cycle, 2 foot, 3 other */
    uint16_t route_fill[4];
    uint16_t route_casing;
    uint8_t  route_casing_extra;   /* px added to the 3 px half-width */

    /* finish flag drawn at the route's destination (RGB565) */
    uint16_t dest_fill, dest_alt, dest_pole;

    /* upright labels drawn into the map framebuffer (RGB, 0..255) */
    uint8_t label_halo[3];
    uint8_t label_text[5][3];      /* index = NAV_V_LABEL_* */

    /* HUD (LVGL lv_color_hex values, 0xRRGGBB) */
    uint32_t hud_screen_bg;
    uint32_t hud_plate;
    uint32_t hud_ink;
    uint32_t hud_dim;
    uint32_t hud_accent;
    uint32_t hud_arrow;
    uint32_t hud_cc;
    uint32_t hud_warn;
    uint32_t hud_off;
    uint32_t hud_button;
    uint32_t hud_field;
    uint32_t hud_border;
    uint8_t  hud_border_w;       /* 0 = no outline */
    uint8_t  hud_radius;         /* plates and rows (px) */
    uint8_t  hud_radius_btn;     /* buttons (px) */
    uint8_t  hud_radius_small;   /* the distance pill (px) */
    uint8_t  hud_opa_plate;      /* LVGL opacity, 0..255 */
    uint8_t  hud_opa_box;
    uint8_t  hud_opa_btn;
    uint8_t  hud_opa_off;
} nav_style_palette_t;

/* Current style; loads the NVS choice on first use. Any task. */
nav_style_t nav_style_get(void);

/* Palette for the current style. The pointer is to a static table and never
 * changes; call this once per draw/render and keep the pointer for the pass. */
const nav_style_palette_t *nav_style_palette(void);

/* Uncased minor roads on the base map. */
uint16_t nav_style_minor_road(const nav_style_palette_t *palette, bool footpath);

/* Change the style (persisted to NVS). Returns true when it actually
 * changed. Does not touch LVGL or the map; nav_screen.c and ble_nav.c do
 * that after calling it. Any task. */
bool nav_style_set(nav_style_t style);

/* Advance to the next style and return it. */
nav_style_t nav_style_next(void);

/* "classic" / "neon" / "roadster" (logs and console command). */
const char *nav_style_name(nav_style_t style);

/* Short all-caps label for the 96 px STYLE button. */
const char *nav_style_short_name(nav_style_t style);

/* Parse a style name or index ("0".."2"); false when unknown. */
bool nav_style_parse(const char *text, nav_style_t *out);

#ifdef __cplusplus
}
#endif
