#include "display_video.h"
#include "rpi_aa_overlay.h"
#include "rpi_fbdev.h"

#include <stdint.h>
#include <string.h>

static inline uint8_t clamp_u8(int v)
{
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

esp_err_t display_video_init(void)
{
    return ESP_OK;
}

/* Offscreen staging framebuffer so YUV420 + AA HUD overlay are composited in RAM
 * and copied to /dev/fb0 in one shot (eliminates HUD flicker during LCD scanout). */
static uint32_t s_stage_fb[800 * 480];

/* Fast integer BT.601 I420 (YUV420 planar) -> 32-bit XRGB8888 blit via staging buffer. */
esp_err_t display_video_show_yuv420(const uint8_t *yuv,
                                    uint16_t src_w, uint16_t src_h)
{
    if (!rpi_fbdev_is_video_active()) {
        return ESP_OK;
    }
    if (!yuv || src_w == 0 || src_h == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t dst_w = 0, dst_h = 0, stride = 0;
    uint8_t *fb = rpi_fbdev_get_mem(&dst_w, &dst_h, &stride);
    if (!fb || dst_w == 0 || dst_h == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    bool use_stage = (dst_w == 800 && dst_h == 480 && stride == 800 * 4);
    uint8_t *target = use_stage ? (uint8_t *)s_stage_fb : fb;

    const uint8_t *y_plane = yuv;
    const uint8_t *u_plane = y_plane + (size_t)src_w * src_h;
    const uint8_t *v_plane = u_plane + ((size_t)src_w * src_h) / 4U;
    uint32_t uv_stride = src_w / 2U;

    bool flip = rpi_fbdev_get_flip();
    for (uint32_t dy = 0; dy < dst_h; dy++) {
        if (!rpi_fbdev_is_video_active()) return ESP_OK;
        uint32_t sy = (dy * src_h) / dst_h;
        const uint8_t *y_row = y_plane + sy * src_w;
        const uint8_t *u_row = u_plane + (sy >> 1) * uv_stride;
        const uint8_t *v_row = v_plane + (sy >> 1) * uv_stride;
        uint32_t out_y = flip ? (dst_h - 1U - dy) : dy;
        uint32_t *dst_row = (uint32_t *)(target + out_y * stride);

        for (uint32_t dx = 0; dx < dst_w; dx++) {
            uint32_t sx = (dx * src_w) / dst_w;
            int y = (int)y_row[sx] - 16;
            int u = (int)u_row[sx >> 1] - 128;
            int v = (int)v_row[sx >> 1] - 128;
            int c = 298 * y + 128;
            uint8_t r = clamp_u8((c + 409 * v) >> 8);
            uint8_t g = clamp_u8((c - 100 * u - 208 * v) >> 8);
            uint8_t b = clamp_u8((c + 516 * u) >> 8);
            uint32_t out_x = flip ? (dst_w - 1U - dx) : dx;
            dst_row[out_x] = 0xFF000000U | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
        }
    }

    if (rpi_fbdev_is_video_active()) {
        rpi_aa_overlay_draw(target, dst_w, dst_h, stride);
        if (use_stage && rpi_fbdev_is_video_active()) {
            memcpy(fb, s_stage_fb, sizeof s_stage_fb);
        }
    }

    return ESP_OK;
}

esp_err_t display_video_submit_yuv420(const uint8_t *yuv,
                                      uint16_t src_w, uint16_t src_h,
                                      display_video_done_cb_t done_cb,
                                      void *done_ctx)
{
    esp_err_t err = display_video_show_yuv420(yuv, src_w, src_h);
    if (done_cb) done_cb(done_ctx);
    return err;
}

esp_err_t display_video_fence(display_video_done_cb_t done_cb, void *done_ctx)
{
    if (done_cb) done_cb(done_ctx);
    return ESP_OK;
}

void display_video_yield_panel(void)
{
    rpi_fbdev_set_video_active(false);
}
