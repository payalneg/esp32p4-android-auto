#include "nav_style.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_log.h"

#ifndef ESP_PLATFORM
/* Host test builds have no NVS; the palette still works. */
typedef int esp_err_t;
typedef int nvs_handle_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define nvs_open(...) ESP_FAIL
#define nvs_get_u8(...) ESP_FAIL
#define nvs_set_u8(...) ESP_FAIL
#define nvs_commit(...) ESP_FAIL
#define nvs_close(...) ((void)0)
#else
#include "nvs.h"
#endif

static const char *TAG = "nav_style";

#define NVS_NS  "nav"
#define NVS_KEY "style"

#define RGB565(r, g, b) \
    ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

/* All HUD colours below are 0xRRGGBB, as the LVGL labels take them. */
static const nav_style_palette_t k_palettes[NAV_STYLE_COUNT] = {
    [NAV_STYLE_CLASSIC] = {
        .land          = RGB565(246, 245, 240),
        .bg            = 0x4A69,             /* muted slate, the old BG_COLOUR */
        .water         = RGB565(142, 198, 232),
        .water_edge    = RGB565(110, 174, 214),
        .green         = RGB565(205, 231, 186),
        .building      = RGB565(224, 217, 206),
        .building_edge = RGB565(194, 184, 169),
        .rail          = RGB565(115, 115, 115),
        .tram          = RGB565(145, 145, 145),
        .road_fill = {
            RGB565(247, 190, 102), RGB565(252, 214, 134),
            RGB565(255, 242, 175), RGB565(255, 255, 255),
            RGB565(255, 255, 255), RGB565(178, 172, 162),
            RGB565(48, 156, 224),
        },
        .road_casing = {
            RGB565(198, 134, 52), RGB565(204, 164, 88),
            RGB565(204, 190, 132), RGB565(190, 188, 180),
            RGB565(206, 204, 196), 0,
            RGB565(230, 244, 252),
        },
        .marker_fill  = 0x1B1B,
        .marker_ring  = 0xFFFF,
        .route_fill   = { 0x1B1B, 0x2D49, 0xFD20, 0xA2DC },
        .route_casing = 0xFFFF,
        .route_casing_extra = 1,
        .dest_fill = RGB565(229, 57, 53),
        .dest_alt = 0xFFFF,
        .dest_pole = RGB565(45, 50, 55),
        .label_halo   = { 255, 255, 255 },
        .label_text   = {
            [0] = { 0x18, 0x1B, 0x20 },   /* place */
            [1] = { 0x15, 0x62, 0x92 },   /* water */
            [2] = { 0x24, 0x66, 0x24 },   /* park */
            [3] = { 0x26, 0x2A, 0x30 },   /* street */
            [4] = { 0x7A, 0x4B, 0x12 },   /* landmark */
        },
        .hud_screen_bg  = 0x101418,
        .hud_plate      = 0x101418,
        .hud_ink        = 0xFFFFFF,
        .hud_dim        = 0xC8D0D8,
        .hud_accent     = 0xFFFFFF,
        .hud_arrow      = 0xFFFFFF,
        .hud_cc         = 0x33FF66,
        .hud_warn       = 0xFF7043,
        .hud_off        = 0xB3261E,
        .hud_button     = 0x3A4450,
        .hud_field      = 0x0C1116,
        .hud_border     = 0,
        .hud_border_w   = 0,
        .hud_radius     = 10,
        .hud_radius_btn = 12,
        .hud_radius_small = 8,
        .hud_opa_plate  = 153,             /* LV_OPA_60 */
        .hud_opa_box    = 204,             /* LV_OPA_80 */
        .hud_opa_btn    = 179,             /* LV_OPA_70 */
        .hud_opa_off    = 230,             /* LV_OPA_90 */
    },
    [NAV_STYLE_NEON] = {
        .land          = RGB565(5, 13, 30),
        .bg            = RGB565(2, 8, 20),
        .water         = RGB565(11, 45, 99),
        .water_edge    = RGB565(20, 80, 140),
        .green         = RGB565(6, 26, 28),
        .building      = RGB565(15, 34, 73),
        .building_edge = RGB565(23, 53, 94),
        .rail          = RGB565(40, 83, 127),
        .tram          = RGB565(30, 62, 96),
        .road_fill = {
            RGB565(124, 210, 255), RGB565(92, 190, 255),
            RGB565(70, 166, 242), RGB565(64, 142, 216),
            RGB565(46, 104, 164), RGB565(58, 110, 150),
            RGB565(61, 217, 200),
        },
        .road_casing = {
            RGB565(46, 126, 204), RGB565(38, 104, 176),
            RGB565(32, 86, 148), RGB565(26, 68, 118),
            RGB565(20, 50, 88), 0,
            RGB565(24, 112, 110),
        },
        .marker_fill  = RGB565(242, 251, 255),
        .marker_ring  = RGB565(60, 168, 255),
        .route_fill   = {
            RGB565(166, 255, 61), RGB565(61, 255, 200),
            RGB565(255, 194, 90), RGB565(199, 146, 255),
        },
        .route_casing = RGB565(60, 143, 30),
        .route_casing_extra = 2,
        .dest_fill = RGB565(166, 255, 61),
        .dest_alt = RGB565(11, 26, 6),
        .dest_pole = RGB565(234, 246, 255),
        .label_halo   = { 2, 8, 20 },
        .label_text   = {
            [0] = { 234, 246, 255 },
            [1] = { 127, 200, 255 },
            [2] = { 107, 224, 192 },
            [3] = { 234, 246, 255 },
            [4] = { 255, 210, 122 },
        },
        .hud_screen_bg  = 0x01040C,
        .hud_plate      = 0x010611,
        .hud_ink        = 0xEAF6FF,
        .hud_dim        = 0x7FA6D6,
        .hud_accent     = 0x62C2FF,
        .hud_arrow      = 0x62C2FF,
        .hud_cc         = 0x96FF3C,
        .hud_warn       = 0xFF9A4A,
        .hud_off        = 0xB3261E,
        .hud_button     = 0x0F2A4A,
        .hud_field      = 0x01040C,
        .hud_border     = 0x2668A8,
        .hud_border_w   = 1,
        .hud_radius     = 12,
        .hud_radius_btn = 14,
        .hud_radius_small = 10,
        .hud_opa_plate  = 204,
        .hud_opa_box    = 204,
        .hud_opa_btn    = 190,
        .hud_opa_off    = 230,
    },
    [NAV_STYLE_ROADSTER] = {
        .land          = RGB565(6, 1, 1),
        .bg            = RGB565(4, 0, 0),
        .water         = RGB565(2, 0, 0),
        .water_edge    = RGB565(42, 8, 6),
        .green         = RGB565(31, 5, 4),
        .building      = RGB565(52, 8, 7),
        .building_edge = RGB565(90, 15, 11),
        .rail          = RGB565(110, 36, 30),
        .tram          = RGB565(150, 48, 40),
        .road_fill = {
            RGB565(255, 92, 74), RGB565(232, 60, 44),
            RGB565(200, 46, 34), RGB565(168, 36, 26),
            RGB565(124, 25, 19), RGB565(90, 20, 16),
            RGB565(210, 70, 56),
        },
        .road_casing = {
            RGB565(120, 20, 14), RGB565(98, 16, 11),
            RGB565(74, 12, 8), RGB565(58, 9, 6),
            RGB565(42, 7, 5), 0,
            RGB565(80, 14, 10),
        },
        .marker_fill  = RGB565(255, 226, 218),
        .marker_ring  = RGB565(255, 58, 40),
        .route_fill   = {
            RGB565(255, 226, 218), RGB565(255, 176, 166),
            RGB565(255, 194, 122), RGB565(255, 138, 126),
        },
        .route_casing = RGB565(255, 58, 40),
        .route_casing_extra = 2,
        .dest_fill = RGB565(255, 226, 218),
        .dest_alt = RGB565(255, 58, 40),
        .dest_pole = RGB565(255, 58, 40),
        .label_halo   = { 10, 2, 2 },
        .label_text   = {
            [0] = { 255, 226, 218 },
            [1] = { 255, 156, 142 },
            [2] = { 255, 138, 126 },
            [3] = { 255, 226, 218 },
            [4] = { 255, 208, 160 },
        },
        .hud_screen_bg  = 0x040000,
        .hud_plate      = 0x0C0101,
        .hud_ink        = 0xFFE2DA,
        .hud_dim        = 0xC8786E,
        .hud_accent     = 0xFF4636,
        .hud_arrow      = 0xFF4636,
        .hud_cc         = 0xFF4636,
        .hud_warn       = 0xFFB020,
        .hud_off        = 0xD62A20,
        .hud_button     = 0x2A0806,
        .hud_field      = 0x0C0202,
        .hud_border     = 0x8A1E18,
        .hud_border_w   = 1,
        .hud_radius     = 16,
        .hud_radius_btn = 14,
        .hud_radius_small = 14,
        .hud_opa_plate  = 220,
        .hud_opa_box    = 220,
        .hud_opa_btn    = 210,
        .hud_opa_off    = 240,
    },
};

static atomic_int s_style = ATOMIC_VAR_INIT(-1);

static int style_from_nvs(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return NAV_STYLE_CLASSIC;
    const bool ok = nvs_get_u8(h, NVS_KEY, &v) == ESP_OK;
    nvs_close(h);
    return (ok && v < NAV_STYLE_COUNT) ? (int)v : (int)NAV_STYLE_CLASSIC;
}

nav_style_t nav_style_get(void)
{
    int s = atomic_load(&s_style);
    if (s < 0 || s >= NAV_STYLE_COUNT) {
        s = style_from_nvs();
        atomic_store(&s_style, s);
    }
    return (nav_style_t)s;
}

const nav_style_palette_t *nav_style_palette(void)
{
    return &k_palettes[nav_style_get()];
}

uint16_t nav_style_minor_road(const nav_style_palette_t *palette, bool footpath)
{
    if (palette == &k_palettes[NAV_STYLE_ROADSTER])
        return footpath ? RGB565(95, 55, 53) : RGB565(136, 76, 68);
    if (palette == &k_palettes[NAV_STYLE_NEON])
        return footpath ? RGB565(47, 70, 91) : RGB565(66, 100, 128);
    return footpath ? RGB565(199, 193, 184) : RGB565(178, 172, 162);
}

static void style_save(int s)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "cannot open NVS to save style %d", s);
        return;
    }
    if (nvs_set_u8(h, NVS_KEY, (uint8_t)s) == ESP_OK) {
        const esp_err_t e = nvs_commit(h);
        if (e != ESP_OK) ESP_LOGW(TAG, "nvs commit style failed: %d", (int)e);
    } else {
        ESP_LOGW(TAG, "nvs set style failed");
    }
    nvs_close(h);
}

bool nav_style_set(nav_style_t style)
{
    if (style < 0 || style >= NAV_STYLE_COUNT) return false;
    const nav_style_t old = nav_style_get();
    if (old == style) return false;
    atomic_store(&s_style, (int)style);
    style_save((int)style);
    ESP_LOGI(TAG, "map style %s -> %s", nav_style_name(old),
             nav_style_name(style));
    return true;
}

nav_style_t nav_style_next(void)
{
    const nav_style_t old = nav_style_get();
    const nav_style_t next = (nav_style_t)(((int)old + 1) % NAV_STYLE_COUNT);
    nav_style_set(next);
    return next;
}

const char *nav_style_name(nav_style_t style)
{
    switch (style) {
        case NAV_STYLE_CLASSIC:  return "classic";
        case NAV_STYLE_NEON:     return "neon";
        case NAV_STYLE_ROADSTER: return "roadster";
        default:                 return "?";
    }
}

const char *nav_style_short_name(nav_style_t style)
{
    switch (style) {
        case NAV_STYLE_CLASSIC:  return "LIGHT";
        case NAV_STYLE_NEON:     return "NEON";
        case NAV_STYLE_ROADSTER: return "ROAD";
        default:                 return "STYLE";
    }
}

bool nav_style_parse(const char *text, nav_style_t *out)
{
    if (!text || !out) return false;
    for (int i = 0; i < NAV_STYLE_COUNT; i++) {
        if (strcasecmp(text, nav_style_name((nav_style_t)i)) == 0) {
            *out = (nav_style_t)i;
            return true;
        }
    }
    char *end = NULL;
    const long n = strtol(text, &end, 10);
    if (end != text && *end == '\0' && n >= 0 && n < NAV_STYLE_COUNT) {
        *out = (nav_style_t)n;
        return true;
    }
    return false;
}
