#include "nav_route.h"

#include <math.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "nav_map.h"
#include "nav_style.h"
#include "nav_tiles.h"

static const char *TAG = "nav_route";

/* The line's colours and casing width come from nav_style.c: classic blue on
 * white, Neon Blue lime on a green glow, Roadster white-hot on a red glow. */
#define ROUTE_HALF    3        /* half width, pixels */
#define DASH_PX       16
#define DASH_PERIOD   34       /* includes space for two round caps */

static int32_t *s_pts;         /* lat/lon pairs, 1e7 fixed point */
static int32_t *s_px;          /* screen pixels, recomputed per frame */
static uint8_t *s_on;          /* near the screen this frame */
static uint8_t s_types[NAV_ROUTE_MAX_POINTS];
static size_t   s_count;
static nav_guide_t s_guide;

bool nav_route_set(const uint8_t *points, size_t bytes, bool typed)
{
    const size_t stride = typed ? 9 : 8;
    const size_t n = bytes / stride;
    if (!points || bytes % stride || n < 2 || n > NAV_ROUTE_MAX_POINTS) {
        ESP_LOGW(TAG, "route of %u points rejected", (unsigned)n);
        return false;
    }
    if (!s_pts) {
        s_pts = heap_caps_malloc(NAV_ROUTE_MAX_POINTS * 8,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_pts) return false;
    }
    for (size_t i = 0; i < n; i++) {
        memcpy(s_pts + i * 2, points + i * stride, 8);
        s_types[i] = typed ? points[i * stride + 8] : 0;
    }
    s_count = n;
    ESP_LOGI(TAG, "route of %u points", (unsigned)n);
    return true;
}

void nav_route_clear(void)
{
    s_count = 0;
    s_guide.valid = false;
}

size_t nav_route_count(void) { return s_count; }

void nav_route_set_guide(const nav_guide_t *g)
{
    if (g) s_guide = *g;
}

void nav_route_get_guide(nav_guide_t *out)
{
    if (out) *out = s_guide;
}

/* Round dash caps and joins. */
static inline void stamp(uint16_t *dst, int w, int h, int cx, int cy,
                         int half, uint16_t c)
{
    for (int yy = cy - half; yy <= cy + half; yy++) {
        if (yy < 0 || yy >= h) continue;
        uint16_t *row = dst + (size_t)yy * w;
        for (int xx = cx - half; xx <= cx + half; xx++) {
            if (xx < 0 || xx >= w) continue;
            if ((xx-cx)*(xx-cx) + (yy-cy)*(yy-cy) > half*(half+1)) continue;
            row[xx] = c;
        }
    }
}

static void draw_dash(uint16_t *dst, int w, int h, int ax, int ay,
                      int bx, int by, int half, uint16_t c);

static void draw_span(uint16_t *dst, int w, int h,
                      int x0, int y0, int x1, int y1, int half, uint16_t c,
                      float length, float phase)
{
    /* Clip to the screen first. A route holds whole straight stretches as one
     * segment, so an end can land tens of thousands of pixels away — stepping
     * that pixel by pixel and clipping inside the loop cost far more than
     * drawing everything visible. Liang-Barsky against the panel grown by the
     * line's half width. */
    const float fdx = (float)(x1 - x0), fdy = (float)(y1 - y0);
    const float pq[4][2] = {
        { -fdx, (float)(x0 + half) },          /* left   */
        {  fdx, (float)(w + half - x0) },      /* right  */
        { -fdy, (float)(y0 + half) },          /* top    */
        {  fdy, (float)(h + half - y0) },      /* bottom */
    };
    float t0 = 0.0f, t1 = 1.0f;
    for (int k = 0; k < 4; k++) {
        if (pq[k][0] == 0.0f) {
            if (pq[k][1] < 0.0f) return;       /* parallel and outside */
            continue;
        }
        const float r = pq[k][1] / pq[k][0];
        if (pq[k][0] < 0.0f) { if (r > t1) return; if (r > t0) t0 = r; }
        else                 { if (r < t0) return; if (r < t1) t1 = r; }
    }
    /* Skip whole offscreen dashes without changing their phase. */
    const float start = t0 * length, end = t1 * length;
    const float inv = 1.0f / length;
    const float first = start - fmodf(phase + start, DASH_PERIOD);
    for (float d = first; d < end; d += DASH_PERIOD) {
        const float a = fmaxf(d, start) * inv;
        const float b = fminf(d + DASH_PX, end) * inv;
        if (b <= a) continue;
        draw_dash(dst, w, h, x0 + lroundf(a * fdx), y0 + lroundf(a * fdy),
                  x0 + lroundf(b * fdx), y0 + lroundf(b * fdy), half, c);
    }
}

static void draw_dash(uint16_t *dst, int w, int h, int ax, int ay,
                      int bx, int by, int half, uint16_t c)
{
    const int dx = abs(bx - ax), dy = abs(by - ay);
    const int steps = (dx > dy ? dx : dy);
    if (steps == 0) {
        stamp(dst, w, h, ax, ay, half, c);
        return;
    }
    if (dx >= dy) {
        /* Mostly horizontal: one pass per row of the thickness, stepping x
         * inside it. A vertical bar per column is the obvious way and the
         * slow one — PSRAM charges a cache-line fetch for every 2-byte write
         * that misses, and a bar of seven pixels misses seven times. Sweeping
         * along x keeps consecutive writes in the same line. */
        for (int dyo = -half; dyo <= half; dyo++) {
            for (int i = 0; i <= steps; i++) {
                const int cx = ax + (bx - ax) * i / steps;
                const int cy = ay + (by - ay) * i / steps + dyo;
                if (cx < 0 || cx >= w || cy < 0 || cy >= h) continue;
                dst[(size_t)cy * w + cx] = c;
            }
        }
    } else {
        /* Mostly vertical: a horizontal run per row, which is also one
         * contiguous write. */
        for (int i = 0; i <= steps; i++) {
            const int cy = ay + (by - ay) * i / steps;
            if (cy < 0 || cy >= h) continue;
            const int cx = ax + (bx - ax) * i / steps;
            int x0c = cx - half, x1c = cx + half;
            if (x0c < 0) x0c = 0;
            if (x1c >= w) x1c = w - 1;
            uint16_t *row = dst + (size_t)cy * w;
            for (int xx = x0c; xx <= x1c; xx++) row[xx] = c;
        }
    }
    stamp(dst, w, h, ax, ay, half, c);
    stamp(dst, w, h, bx, by, half, c);
}

static inline uint16_t route_blend565(uint16_t bg, uint16_t fg, uint8_t alpha)
{
    const uint32_t a = (uint32_t)alpha >> 3;
    const uint32_t ia = 32U - a;
    const uint32_t b32 = ((uint32_t)bg | ((uint32_t)bg << 16)) & 0x07E0F81FU;
    const uint32_t f32 = ((uint32_t)fg | ((uint32_t)fg << 16)) & 0x07E0F81FU;
    const uint32_t r32 = ((b32 * ia + f32 * a) >> 5) & 0x07E0F81FU;
    return (uint16_t)(r32 | (r32 >> 16));
}

static void draw_glow_seg(uint16_t *dst, int w, int h,
                          int ax, int ay, int bx, int by,
                          int half, uint16_t col, uint8_t alpha)
{
    int minx = (ax < bx ? ax : bx) - half;
    int maxx = (ax > bx ? ax : bx) + half;
    int miny = (ay < by ? ay : by) - half;
    int maxy = (ay > by ? ay : by) + half;
    if (minx < 0) minx = 0;
    if (miny < 0) miny = 0;
    if (maxx >= w) maxx = w - 1;
    if (maxy >= h) maxy = h - 1;
    if (minx > maxx || miny > maxy) return;

    const float dx = (float)(bx - ax), dy = (float)(by - ay);
    const float len2 = dx * dx + dy * dy;
    const float inv_len2 = len2 > 1.0f ? (1.0f / len2) : 0.0f;
    const float r2 = (float)(half * half);

    for (int y = miny; y <= maxy; y++) {
        uint16_t *row = dst + (size_t)y * w;
        const float py = (float)(y - ay);
        for (int x = minx; x <= maxx; x++) {
            const float px = (float)(x - ax);
            float t = (px * dx + py * dy) * inv_len2;
            if (t < 0.0f) t = 0.0f;
            else if (t > 1.0f) t = 1.0f;
            const float ex = px - t * dx;
            const float ey = py - t * dy;
            const float d2 = ex * ex + ey * ey;
            if (d2 > r2) continue;
            if (alpha >= 250) {
                row[x] = col;
            } else {
                row[x] = route_blend565(row[x], col, alpha);
            }
        }
    }
}

void nav_route_draw(uint16_t *dst, int w, int h)
{
    if (!dst || s_count < 2 || !s_pts) return;
    if (!s_px) {
        s_px = heap_caps_malloc(NAV_ROUTE_MAX_POINTS * sizeof(int32_t) * 2,
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_on = heap_caps_malloc(NAV_ROUTE_MAX_POINTS,
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_px || !s_on) {
            heap_caps_free(s_px);
            heap_caps_free(s_on);
            s_px = NULL;
            s_on = NULL;
            return;
        }
    }

    /* Which points are anywhere near the screen, in latitude and longitude —
     * plain integer comparisons on the wire's own units. This is what keeps a
     * long route cheap: it used to project every point of a four-kilometre
     * line, at a logarithm and a tangent each, and that alone was 40 ms of
     * the frame. */
    nav_map_proj_t proj;
    if (!nav_map_get_proj(&proj, w, h)) return;
    const int margin_px = (w > h ? w : h);
    const float c = fabsf(proj.cos_heading), s = fabsf(proj.sin_heading);
    const int hw = (w + 1) / 2 + margin_px, hh = (h + 1) / 2 + margin_px;
    const int64_t dlon = (int64_t)ceilf((c * hw + s * hh) / proj.kx);
    const int64_t dlat = (int64_t)ceilf((s * hw + c * hh) / proj.ky);
    const int64_t lat_lo = proj.lat_e7 - dlat, lat_hi = proj.lat_e7 + dlat;
    const int64_t lon_lo = proj.lon_e7 - dlon, lon_hi = proj.lon_e7 + dlon;

    for (size_t i = 0; i < s_count; i++) {
        const int32_t la = s_pts[i * 2], lo = s_pts[i * 2 + 1];
        s_on[i] = (la >= lat_lo && la <= lat_hi && lo >= lon_lo && lo <= lon_hi);
    }

    /* Place what the spans below need — a point is wanted if it or either
     * neighbour is near the screen — using the projection built once for
     * the view's centre and heading. */
    int32_t *px = s_px;
    bool any = false;
    for (size_t i = 0; i < s_count; i++) {
        const bool wanted = s_on[i] ||
                            (i > 0 && s_on[i - 1]) ||
                            (i + 1 < s_count && s_on[i + 1]);
        if (!wanted) continue;
        int x, y;
        nav_map_project(&proj, s_pts[i * 2], s_pts[i * 2 + 1], &x, &y);
        px[i * 2]     = x;
        px[i * 2 + 1] = y;
        any = true;
    }
    if (!any) return;

    /* Continuous glowing neon ribbon in NEON / ROADSTER; crisp dashed line in CLASSIC. */
    const nav_style_t style = nav_style_get();
    const nav_style_palette_t *st = nav_style_palette();
    if (style == NAV_STYLE_NEON || style == NAV_STYLE_ROADSTER) {
        /* Pass 0: soft wide outer bloom; Pass 1: bright inner glow; Pass 2: crisp solid core */
        const int halves[3]   = { ROUTE_HALF + 7, ROUTE_HALF + 3, ROUTE_HALF };
        const uint8_t alphas[3] = { 72, 148, 255 };
        for (int pass = 0; pass < 3; pass++) {
            for (size_t i = 0; i + 1 < s_count; i++) {
                if (!s_on[i] && !s_on[i + 1]) continue;
                const uint8_t type = s_types[i];
                const uint16_t col = (pass < 2) ? st->route_casing
                                                : st->route_fill[type < 4 ? type : 0];
                draw_glow_seg(dst, w, h, px[i * 2], px[i * 2 + 1],
                              px[(i + 1) * 2], px[(i + 1) * 2 + 1],
                              halves[pass], col, alphas[pass]);
            }
        }
        return;
    }

    const int casing_half = ROUTE_HALF + st->route_casing_extra;
    for (int pass = 0; pass < 2; pass++) {
        const int half = pass == 0 ? casing_half : ROUTE_HALF;
        float phase = 0;
        for (size_t i = 0; i + 1 < s_count; i++) {
            /* Measure before rotation and pixel rounding, including hidden
             * segments, so the pattern stays anchored when panning. */
            const int32_t *p = &s_pts[2 * i];
            const float dx = (float)((int64_t)p[3] - p[1]) * proj.kx;
            const float dy = (float)((int64_t)p[2] - p[0]) * proj.ky;
            const float length = sqrtf(dx * dx + dy * dy);
            if (length <= 0) continue;
            const float offset = phase;
            phase += length;
            if (phase >= DASH_PERIOD) phase = fmodf(phase, DASH_PERIOD);
            if (!s_on[i] && !s_on[i + 1]) continue;
            /* Road, cycleway, footway, other; palette carries the colours. */
            const uint8_t type = s_types[i];
            const uint16_t c = pass == 0 ? st->route_casing
                : st->route_fill[type < 4 ? type : 0];
            draw_span(dst, w, h, px[i * 2], px[i * 2 + 1],
                      px[(i + 1) * 2], px[(i + 1) * 2 + 1], half, c, length, offset);
        }
    }
}

static void fill_rect(uint16_t *dst, int w, int h,
                      int x0, int y0, int x1, int y1, uint16_t c)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > w) x1 = w;
    if (y1 > h) y1 = h;
    for (int y = y0; y < y1; y++) {
        uint16_t *row = dst + (size_t)y * w;
        for (int x = x0; x < x1; x++) row[x] = c;
    }
}

/* Checkered finish flag at the route's destination. Anchored at the last
 * route point (pole foot), clamped just inside the panel so the whole flag
 * stays visible even when the destination is off-screen. */
void nav_route_draw_end(uint16_t *dst, int w, int h)
{
    if (!dst || w <= 0 || h <= 0 || s_count < 2 || !s_pts) return;
    nav_map_proj_t proj;
    if (!nav_map_get_proj(&proj, w, h)) return;

    int x, y;
    nav_map_project(&proj, s_pts[(s_count - 1) * 2],
                    s_pts[(s_count - 1) * 2 + 1], &x, &y);
    if (x < 4) x = 4;
    if (x > w - 28) x = w - 28;
    if (y < 38) y = 38;
    if (y > h - 6) y = h - 6;

    const nav_style_palette_t *st = nav_style_palette();
    const int top = y - 32;

    /* Foot, pole and flag frame in the contrasting pole colour. */
    fill_rect(dst, w, h, x - 6, y - 2, x + 7, y + 1, st->dest_pole);
    fill_rect(dst, w, h, x - 1, top, x + 2, y - 1, st->dest_pole);
    const int fx = x + 2, fy = top;
    fill_rect(dst, w, h, fx, fy, fx + 22, fy + 17, st->dest_pole);

    /* 4 x 3 checker cells, 5 px each, inside a 1 px frame. */
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 4; c++) {
            const uint16_t col = ((r + c) & 1) ? st->dest_alt : st->dest_fill;
            fill_rect(dst, w, h,
                      fx + 1 + c * 5, fy + 1 + r * 5,
                      fx + 1 + (c + 1) * 5, fy + 1 + (r + 1) * 5, col);
        }
    }
}
