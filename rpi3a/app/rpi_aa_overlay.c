#include <string.h>
#include "rpi_aa_overlay.h"
#include "debug_overlay.h"
#include "rpi_fbdev.h"
#include "rpi_tick.h"
#include "rpi_vesc.h"
#include "settings_wrapper.h"
#include "lvgl/lvgl.h"

#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* Exact coordinates & styling from main/aa_overlay.c (800x480 landscape). */
#define USER_W          800
#define USER_H          480
#define BAR_BOTTOM_PAD  3
#define SPEED_LEFT_X    150
#define BATT_RIGHT_X    678
#define GLOBAL_ALPHA    230u

#define COL_TEXT        0xFFFFFFu
#define COL_OUTLINE     0x000000u
#define COL_BATT_OK     0x4CFF42u  /* matches RGB565 0x4FE8 lime */
#define COL_BATT_MID    0xFFA400u  /* matches RGB565 0xFD20 amber */
#define COL_BATT_LOW    0xFF0000u  /* matches RGB565 0xF800 red */

#define BATT_W          28
#define BATT_H          14
#define BATT_TIP_W      3
#define BATT_TIP_H      6

extern const lv_font_t lv_font_Antonio_Regular_64;
extern const lv_font_t lv_font_Antonio_Regular_22;
LV_IMG_DECLARE(_cruise_control_alpha_38x38);

static const uint8_t bpp4_opa[16] = {
      0, 17, 34, 51, 68, 85, 102, 119,
    136, 153, 170, 187, 204, 221, 238, 255
};

typedef struct {
    uint8_t *fb;
    uint32_t w;
    uint32_t h;
    uint32_t stride;
    bool     flip;
    aa_overlay_backup_t *backup;
} ovl_ctx_t;

static inline uint32_t div255(uint32_t x)
{
    return (x + 1u + ((x + 1u) >> 8)) >> 8;
}

static inline void save_block(uint32_t *base, aa_overlay_backup_t *backup, uint32_t pos)
{
    unsigned block = pos >> 5;
    unsigned word = block >> 5;
    uint32_t bit = 1u << (block & 31u);
    if (!(backup->mask[word] & bit)) {
        unsigned off = block << 5;
        memcpy(&backup->saved[off], base + off, 32 * sizeof(*base));
        backup->mask[word] |= bit;
    }
}

static inline void blend_pixel(const ovl_ctx_t *c, int ux, int uy,
                               uint32_t rgb, uint8_t alpha)
{
    if (alpha == 0) return;
    if ((unsigned)ux >= c->w || (unsigned)uy >= c->h) return;

    uint32_t ox = c->flip ? (c->w - 1U - (uint32_t)ux) : (uint32_t)ux;
    uint32_t oy = c->flip ? (c->h - 1U - (uint32_t)uy) : (uint32_t)uy;
    uint32_t *dst;
    if (c->backup && c->backup->portrait) {
        uint32_t *base = (uint32_t *)c->fb;
        uint32_t pos = ox * 480u + (479u - oy);
        save_block(base, c->backup, pos);
        dst = base + pos;
    } else if (c->backup) {
        uint32_t *base = (uint32_t *)c->fb;
        uint32_t pos = oy * 800u + ox;
        save_block(base, c->backup, pos);
        dst = base + pos;
    } else {
        dst = (uint32_t *)(c->fb + oy * c->stride) + ox;
    }

    if (alpha == 255) {
        *dst = 0xFF000000U | rgb;
        return;
    }

    uint32_t bg = *dst;
    uint32_t r1 = (rgb >> 16) & 0xFFu;
    uint32_t g1 = (rgb >> 8)  & 0xFFu;
    uint32_t b1 =  rgb        & 0xFFu;
    uint32_t r2 = (bg  >> 16) & 0xFFu;
    uint32_t g2 = (bg  >> 8)  & 0xFFu;
    uint32_t b2 =  bg         & 0xFFu;
    uint32_t inv = 255u - alpha;
    uint32_t r = div255(r1 * alpha + r2 * inv);
    uint32_t g = div255(g1 * alpha + g2 * inv);
    uint32_t b = div255(b1 * alpha + b2 * inv);
    *dst = 0xFF000000U | (r << 16) | (g << 8) | b;
}

static void fill_rect(const ovl_ctx_t *c, int x, int y, int w, int h,
                      uint32_t rgb, uint8_t alpha)
{
    if (alpha == 0 || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > (int)c->w ? (int)c->w : x + w;
    int y1 = y + h > (int)c->h ? (int)c->h : y + h;
    if (x0 >= x1 || y0 >= y1) return;

    /* Fast sequential path for portrait CW staging buffer (TF811 G2D):
     * columns are contiguous in memory (pos = ox*480 + (479-oy)). */
    if (c->backup && c->backup->portrait) {
        uint32_t *base = (uint32_t *)c->fb;
        uint32_t r1a = ((rgb >> 16) & 0xFFu) * alpha;
        uint32_t g1a = ((rgb >> 8)  & 0xFFu) * alpha;
        uint32_t b1a = ( rgb        & 0xFFu) * alpha;
        uint32_t inv = 255u - alpha;
        uint32_t solid = 0xFF000000U | rgb;
        int ox0 = c->flip ? ((int)c->w - x1) : x0;
        int ox1 = c->flip ? ((int)c->w - x0) : x1;
        int oy0 = c->flip ? ((int)c->h - y1) : y0;
        int oy1 = c->flip ? ((int)c->h - y0) : y1;
        for (int ox = ox0; ox < ox1; ox++) {
            uint32_t pos_start = (uint32_t)ox * 480u + (479u - (uint32_t)(oy1 - 1));
            uint32_t count = (uint32_t)(oy1 - oy0);
            uint32_t pos_end = pos_start + count - 1u;
            for (unsigned blk = pos_start >> 5; blk <= (pos_end >> 5); blk++) {
                save_block(base, c->backup, blk << 5);
            }
            uint32_t *dst = base + pos_start;
            if (alpha == 255) {
                for (uint32_t i = 0; i < count; i++) dst[i] = solid;
            } else {
                for (uint32_t i = 0; i < count; i++) {
                    uint32_t bg = dst[i];
                    uint32_t r = div255(r1a + ((bg >> 16) & 0xFFu) * inv);
                    uint32_t g = div255(g1a + ((bg >> 8)  & 0xFFu) * inv);
                    uint32_t b = div255(b1a + ( bg        & 0xFFu) * inv);
                    dst[i] = 0xFF000000U | (r << 16) | (g << 8) | b;
                }
            }
        }
        return;
    }

    for (int dy = y0; dy < y1; dy++) {
        for (int dx = x0; dx < x1; dx++) {
            blend_pixel(c, dx, dy, rgb, alpha);
        }
    }
}

static inline uint8_t glyph_alpha(const uint8_t *bm,
                                  const lv_font_glyph_dsc_t *g,
                                  int col, int row)
{
    if ((unsigned)col >= g->box_w || (unsigned)row >= g->box_h) return 0;
    int bit_ofs = (row * g->box_w + col) * g->bpp;
    int byte_idx = bit_ofs >> 3;
    int bit_in_byte = bit_ofs & 7;
    switch (g->bpp) {
    case 4: return bpp4_opa[(bm[byte_idx] >> (4 - bit_in_byte)) & 0x0F];
    case 8: return bm[byte_idx];
    case 2: return (uint8_t)(((bm[byte_idx] >> (6 - bit_in_byte)) & 0x03) * 85);
    case 1: return ((bm[byte_idx] >> (7 - bit_in_byte)) & 0x01) ? 255 : 0;
    default: return 0;
    }
}

static uint16_t draw_glyph(const ovl_ctx_t *c, const lv_font_t *font, uint32_t letter,
                           int pen_x, int line_top_y, uint32_t rgb, uint8_t global_alpha)
{
    lv_font_glyph_dsc_t g;
    if (!lv_font_get_glyph_dsc(font, &g, letter, 0)) return 0;
    if (g.box_w == 0 || g.box_h == 0) return g.adv_w;
    const uint8_t *bm = lv_font_get_glyph_bitmap(font, letter);
    if (!bm) return g.adv_w;

    int ascent = font->line_height - font->base_line;
    int gy0 = line_top_y + ascent - g.box_h - g.ofs_y;
    int gx0 = pen_x + g.ofs_x;

    for (int row = 0; row < g.box_h; row++) {
        for (int col = 0; col < g.box_w; col++) {
            uint8_t a = glyph_alpha(bm, &g, col, row);
            if (a == 0) continue;
            uint8_t eff = (uint8_t)(((uint16_t)a * global_alpha) / 255U);
            blend_pixel(c, gx0 + col, gy0 + row, rgb, eff);
        }
    }
    return g.adv_w;
}

static void draw_glyph_halo(const ovl_ctx_t *c, const lv_font_t *font,
                            uint32_t letter, int pen_x, int line_top_y)
{
    lv_font_glyph_dsc_t g;
    if (!lv_font_get_glyph_dsc(font, &g, letter, 0)) return;
    if (g.box_w == 0 || g.box_h == 0) return;
    const uint8_t *bm = lv_font_get_glyph_bitmap(font, letter);
    if (!bm) return;

    int ascent = font->line_height - font->base_line;
    int gy0 = line_top_y + ascent - g.box_h - g.ofs_y;
    int gx0 = pen_x + g.ofs_x;

    for (int row = -1; row <= (int)g.box_h; row++) {
        for (int col = -1; col <= (int)g.box_w; col++) {
            uint32_t remaining = 255;
            uint8_t src[4] = {
                glyph_alpha(bm, &g, col + 1, row),
                glyph_alpha(bm, &g, col - 1, row),
                glyph_alpha(bm, &g, col, row + 1),
                glyph_alpha(bm, &g, col, row - 1),
            };
            for (int i = 0; i < 4; i++) {
                if (!src[i]) continue;
                uint8_t eff = (uint8_t)(((uint16_t)src[i] * GLOBAL_ALPHA) / 255U);
                remaining = (remaining * (255u - eff) + 127u) / 255u;
            }
            uint8_t halo = (uint8_t)(255u - remaining);
            if (halo == 0) continue;
            blend_pixel(c, gx0 + col, gy0 + row, COL_OUTLINE, halo);
        }
    }
}

static int measure_text(const lv_font_t *font, const char *s)
{
    int w = 0;
    while (*s) {
        lv_font_glyph_dsc_t g;
        if (lv_font_get_glyph_dsc(font, &g, (unsigned char)*s++, 0)) w += g.adv_w;
    }
    return w;
}

static inline int line_top_for_baseline(const lv_font_t *f, int baseline_y)
{
    return baseline_y - (f->line_height - f->base_line);
}

static int draw_text_with_halo(const ovl_ctx_t *c, const lv_font_t *font,
                               int pen_x, int line_top_y, const char *s)
{
    int x = pen_x;
    for (const char *p = s; *p; p++) {
        uint32_t ch = (unsigned char)*p;
        draw_glyph_halo(c, font, ch, x, line_top_y);
        lv_font_glyph_dsc_t g;
        if (lv_font_get_glyph_dsc(font, &g, ch, 0)) x += g.adv_w;
    }
    int x0 = pen_x;
    for (const char *p = s; *p; p++) {
        pen_x += draw_glyph(c, font, (unsigned char)*p, pen_x, line_top_y, COL_TEXT, GLOBAL_ALPHA);
    }
    return pen_x - x0;
}

static void draw_alpha_img_tinted(const ovl_ctx_t *c, const lv_img_dsc_t *img,
                                  int x, int y, uint32_t rgb, uint8_t global_alpha)
{
    if (!img || !img->data) return;
    int w = img->header.w;
    int h = img->header.h;
    const uint8_t *p = img->data;
    /* LV_COLOR_DEPTH == 16: LV_IMG_CF_TRUE_COLOR_ALPHA is 3 bytes/pixel (lo, hi, alpha). */
    for (int row = 0; row < h; row++) {
        for (int col = 0; col < w; col++) {
            uint8_t a = p[2];
            p += 3;
            if (a == 0) continue;
            uint8_t eff = (uint8_t)(((uint16_t)a * global_alpha) / 255U);
            blend_pixel(c, x + col, y + row, rgb, eff);
        }
    }
}

static void draw_battery_icon(const ovl_ctx_t *c, int x, int y, int pct)
{
    uint32_t fill = (pct <= 20) ? COL_BATT_LOW
                  : (pct < 50)  ? COL_BATT_MID
                  : COL_BATT_OK;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;

    fill_rect(c, x - 1, y - 1, BATT_W + BATT_TIP_W + 2, BATT_H + 2, COL_OUTLINE, GLOBAL_ALPHA);
    fill_rect(c, x, y, BATT_W, BATT_H, COL_TEXT, GLOBAL_ALPHA);
    fill_rect(c, x + 2, y + 2, BATT_W - 4, BATT_H - 4, COL_OUTLINE, GLOBAL_ALPHA);
    int fill_w = (BATT_W - 4) * pct / 100;
    if (fill_w > 0) fill_rect(c, x + 2, y + 2, fill_w, BATT_H - 4, fill, GLOBAL_ALPHA);
    int tip_y = y + (BATT_H - BATT_TIP_H) / 2;
    fill_rect(c, x + BATT_W, tip_y, BATT_TIP_W, BATT_TIP_H, COL_TEXT, GLOBAL_ALPHA);
}

/* Top-swipe quick action bar geometry (800x480 logical coords) */
#define TOP_BAR_H       78
#define BTN_Y0          12
#define BTN_H           54
#define BTN_DASH_X0     10
#define BTN_DASH_W      148
#define BTN_HUD_X0      166
#define BTN_HUD_W       112
#define DIM_LEFT        298
#define DIM_RIGHT       582
#define BTN_DISC_X0     602
#define BTN_DISC_W      188
#define DIM_MIN         5

/* Called only from the input thread. A drag stays captured outside the track. */
bool rpi_aa_overlay_dim_drag(int x, int y, bool begin)
{
    if (begin && (x < DIM_LEFT-12 || x > DIM_RIGHT+12 || y < 0 || y >= TOP_BAR_H))
        return false;
    if (x < DIM_LEFT) x = DIM_LEFT;
    if (x > DIM_RIGHT) x = DIM_RIGHT;
    int span = DIM_RIGHT - DIM_LEFT;
    int pct = DIM_MIN + ((x-DIM_LEFT)*(100-DIM_MIN) + span/2)/span;
    if (pct != settings_wrapper_get_brightness())
        settings_wrapper_set_brightness((uint8_t)pct);
    return true;
}

static _Atomic uint32_t s_bar_until_ms = 0;
static _Atomic bool s_hud_enabled = true;

bool rpi_aa_overlay_hud_enabled(void)
{
    return atomic_load(&s_hud_enabled);
}

bool rpi_aa_overlay_toggle_hud(void)
{
    bool prev = atomic_load(&s_hud_enabled);
    bool next = !prev;
    atomic_store(&s_hud_enabled, next);
    return next;
}

void rpi_aa_overlay_show_bar(uint32_t duration_ms)
{
    uint32_t until = rpi_tick_ms() + duration_ms;
    s_bar_until_ms = until ? until : 1;
}

void rpi_aa_overlay_hide_bar(void)
{
    s_bar_until_ms = 0;
}

bool rpi_aa_overlay_bar_visible(void)
{
    uint32_t until = atomic_load(&s_bar_until_ms);
    if (until == 0) return false;
    if ((int32_t)(until - rpi_tick_ms()) <= 0) {
        atomic_compare_exchange_strong(&s_bar_until_ms, &until, 0u);
        return false;
    }
    return true;
}

int rpi_aa_overlay_bar_hit(uint16_t x, uint16_t y)
{
    if (!rpi_aa_overlay_bar_visible()) return 0;
    if (y >= BTN_Y0 && y < BTN_Y0 + BTN_H) {
        if (x >= BTN_DASH_X0 && x < BTN_DASH_X0 + BTN_DASH_W) return 1;
        if (x >= BTN_DISC_X0 && x < BTN_DISC_X0 + BTN_DISC_W) return 2;
        if (x >= BTN_HUD_X0  && x < BTN_HUD_X0  + BTN_HUD_W)  return 3;
    }
    return 0;
}

static void draw_action_button(const ovl_ctx_t *c, int x, int y, int w, int h,
                               uint32_t bg_rgb, const char *label)
{
    /* Subtle 1px border + solid button fill */
    fill_rect(c, x - 1, y - 1, w + 2, h + 2, 0xD0DCE8u, 200);
    fill_rect(c, x, y, w, h, bg_rgb, 240);

    const lv_font_t *f = &lv_font_montserrat_22;
    int tw = measure_text(f, label);
    int tx = x + (w - tw) / 2;
    int ty = y + (h - (int)f->line_height) / 2;
    draw_text_with_halo(c, f, tx, ty, label);
}

static void draw_top_action_bar(const ovl_ctx_t *c)
{
    if (!rpi_aa_overlay_bar_visible()) return;
    fill_rect(c, 0, 0, USER_W, TOP_BAR_H, 0x0B0F17u, 220);
    fill_rect(c, 0, TOP_BAR_H - 2, USER_W, 2, 0x334155u, 220);
    draw_action_button(c, BTN_DASH_X0, BTN_Y0, BTN_DASH_W, BTN_H, 0x1F6FEBu, "Dashboard");
    bool hud_on = rpi_aa_overlay_hud_enabled();
    draw_action_button(c, BTN_HUD_X0,  BTN_Y0, BTN_HUD_W,  BTN_H,
                       hud_on ? 0x16A34Au : 0x334155u,
                       hud_on ? "HUD ON" : "HUD OFF");
    draw_action_button(c, BTN_DISC_X0, BTN_Y0, BTN_DISC_W, BTN_H, 0xDC2626u, "Disconnect AA");
    int pct = settings_wrapper_get_brightness();
    if (pct < DIM_MIN) pct = DIM_MIN;
    if (pct > 100) pct = 100;
    int x = DIM_LEFT + ((pct-DIM_MIN)*(DIM_RIGHT-DIM_LEFT)+47)/(100-DIM_MIN);
    char value[8];
    snprintf(value, sizeof value, "%d%%", pct);
    const lv_font_t *font = &lv_font_montserrat_22;
    draw_text_with_halo(c, font, DIM_LEFT, 5, "Brightness");
    draw_text_with_halo(c, font, DIM_RIGHT-measure_text(font,value), 5, value);
    fill_rect(c, DIM_LEFT, 48, DIM_RIGHT-DIM_LEFT, 8, 0x475569u, 255);
    fill_rect(c, DIM_LEFT, 48, x-DIM_LEFT, 8, 0x38BDF8u, 255);
    for (int dy=-13; dy<=13; ++dy) {
        int dx = (int)sqrtf((float)(169-dy*dy));
        fill_rect(c, x-dx, 52+dy, 2*dx+1, 1, 0xF8FAFCu, 255);
    }
}

static void draw_impl(uint8_t *fb, uint32_t fb_w, uint32_t fb_h, uint32_t stride, aa_overlay_backup_t *backup)
{
    if (!fb || fb_w < USER_W || fb_h < USER_H) return;

    ovl_ctx_t ctx = {
        .backup = backup,
        .fb = fb, .w = fb_w, .h = fb_h, .stride = stride,
        .flip = rpi_fbdev_get_flip()
    };

    if (rpi_aa_overlay_hud_enabled()) {
        float spd_kmh = 0.0f;
        int   batt = 0;
        bool  batt_valid = false;
        bool  cc_active = false;
        rpi_vesc_get_hud(&spd_kmh, &batt, &batt_valid, &cc_active);

        if (spd_kmh < 0.0f) spd_kmh = -spd_kmh;
        bool imperial = settings_wrapper_get_use_imperial();
        if (imperial) spd_kmh *= 0.621371f;
        int s = (int)(spd_kmh + 0.5f);
        unsigned speed = s < 0 ? 0u : (s > 999 ? 999u : (unsigned)s);
        if (batt < 0) batt = 0;
        if (batt > 99) batt = 99;

        char speed_buf[8], batt_buf[8];
        snprintf(speed_buf, sizeof(speed_buf), "%u", speed);
        if (batt_valid) snprintf(batt_buf, sizeof(batt_buf), "%d", batt);
        else            snprintf(batt_buf, sizeof(batt_buf), "N/A");

        const lv_font_t *big = &lv_font_Antonio_Regular_64;
        const lv_font_t *sml = &lv_font_Antonio_Regular_22;

        int baseline_y = USER_H - BAR_BOTTOM_PAD;
        int big_top = line_top_for_baseline(big, baseline_y);
        int sml_top = line_top_for_baseline(sml, baseline_y);

        /* Left: Speed + unit + optional cruise icon */
        int x = SPEED_LEFT_X;
        if (cc_active) {
            const lv_img_dsc_t *cc = &_cruise_control_alpha_38x38;
            int ix = SPEED_LEFT_X - cc->header.w - 6;
            int iy = baseline_y - cc->header.h - 2;
            draw_alpha_img_tinted(&ctx, cc, ix - 1, iy, COL_OUTLINE, GLOBAL_ALPHA);
            draw_alpha_img_tinted(&ctx, cc, ix + 1, iy, COL_OUTLINE, GLOBAL_ALPHA);
            draw_alpha_img_tinted(&ctx, cc, ix, iy - 1, COL_OUTLINE, GLOBAL_ALPHA);
            draw_alpha_img_tinted(&ctx, cc, ix, iy + 1, COL_OUTLINE, GLOBAL_ALPHA);
            draw_alpha_img_tinted(&ctx, cc, ix, iy, COL_BATT_OK, GLOBAL_ALPHA);
        }
        x += draw_text_with_halo(&ctx, big, x, big_top, speed_buf);
        x += 4;
        draw_text_with_halo(&ctx, sml, x, sml_top, imperial ? "MPH" : "KM/H");

        /* Right: Battery icon + % (or N/A) */
        const lv_font_t *batt_font = batt_valid ? big : &lv_font_montserrat_48;
        int batt_top = batt_valid ? big_top : line_top_for_baseline(batt_font, baseline_y);
        int batt_digits_w = measure_text(batt_font, batt_buf);
        int pct_w = batt_valid ? measure_text(sml, "%") : 0;
        int icon_total_w = BATT_W + BATT_TIP_W;
        int icon_gap = 6;
        int total_w = icon_total_w + icon_gap + batt_digits_w + (batt_valid ? 1 + pct_w : 0);

        int x0 = BATT_RIGHT_X - total_w;
        int icon_y = baseline_y - (big->line_height - big->base_line) +
                     ((big->line_height - big->base_line) - BATT_H) / 2;
        draw_battery_icon(&ctx, x0, icon_y, batt_valid ? batt : 0);
        int xt = x0 + icon_total_w + icon_gap;
        xt += draw_text_with_halo(&ctx, batt_font, xt, batt_top, batt_buf);
        if (batt_valid) {
            xt += 1;
            draw_text_with_halo(&ctx, sml, xt, sml_top, "%");
        }
    }

    draw_top_action_bar(&ctx);
    char fps[DEBUG_OVERLAY_LINE_LEN], ram[DEBUG_OVERLAY_LINE_LEN];
    if (debug_overlay_video_text(fps, ram)) {
        int y = DEBUG_OVERLAY_Y + (rpi_aa_overlay_bar_visible() ? TOP_BAR_H : 0);
        const lv_font_t *font = &lv_font_montserrat_14;
        fill_rect(&ctx, DEBUG_OVERLAY_X, y, DEBUG_OVERLAY_W, DEBUG_OVERLAY_H, 0, DEBUG_OVERLAY_ALPHA);
        draw_text_with_halo(&ctx, font, DEBUG_OVERLAY_X + DEBUG_OVERLAY_PAD, y + DEBUG_OVERLAY_PAD, fps);
        draw_text_with_halo(&ctx, font, DEBUG_OVERLAY_X + DEBUG_OVERLAY_PAD, y + DEBUG_OVERLAY_PAD + font->line_height, ram);
    }
}

void rpi_aa_overlay_draw(uint8_t *fb, uint32_t fb_w, uint32_t fb_h, uint32_t stride)
{
    draw_impl(fb, fb_w, fb_h, stride, NULL);
}

void rpi_aa_overlay_save_draw(uint32_t *pixels, aa_overlay_backup_t *backup)
{
    memset(backup->mask, 0, sizeof backup->mask);
    draw_impl((uint8_t*)pixels, 800, 480, 3200, backup);
}

void rpi_aa_overlay_restore(uint32_t *pixels, const aa_overlay_backup_t *backup)
{
    for (unsigned w = 0; w < 375; w++) {
        for (uint32_t bits = backup->mask[w]; bits; bits &= bits - 1u) {
            unsigned block = (w << 5) | (unsigned)__builtin_ctz(bits);
            unsigned off = block << 5;
            memcpy(pixels + off, &backup->saved[off], 32 * sizeof(*pixels));
        }
    }
}
