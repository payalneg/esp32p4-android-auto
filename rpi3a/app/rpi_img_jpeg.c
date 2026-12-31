#include "img_jpeg.h"

#include <stdlib.h>
#include <string.h>

#ifdef RPI_HAVE_FFMPEG
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
#endif

static inline uint8_t clamp_u8(int v)
{
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

static inline uint16_t pack_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((uint16_t)(r & 0xF8) << 8) |
                      ((uint16_t)(g & 0xFC) << 3) |
                      ((uint16_t)b >> 3));
}

/* Some Linux images ship an H.264-only libavcodec. Use the existing
 * LVGL TJpgDec for baseline JPEGs in that case, without registering
 * another LVGL image handler or changing the ESP32 configuration. */
#include "lvgl/src/lv_conf_internal.h"
#if LV_USE_SJPG
#include "lvgl/src/extra/libs/sjpg/tjpgd.h"
#else
#undef LV_USE_SJPG
#define LV_USE_SJPG 1
#include "lvgl/src/extra/libs/sjpg/tjpgd.c"
#endif
#if JD_FORMAT != 0
#error "Linux cover decoder expects TJpgDec RGB888"
#endif

struct cover_io {
    const uint8_t *src;
    size_t left;
    uint8_t *dst;
};

static size_t cover_read(JDEC *jd, uint8_t *buf, size_t count)
{
    struct cover_io *io = jd->device;
    if (count > io->left) count = io->left;
    if (buf && count) memcpy(buf, io->src, count);
    io->src += count;
    io->left -= count;
    return count;
}

static int cover_write(JDEC *jd, void *rgb, JRECT *r)
{
    struct cover_io *io = jd->device;
    const uint8_t *px = rgb;
    if (r->right >= jd->width || r->bottom >= jd->height ||
        r->left > r->right || r->top > r->bottom) return 0;
    for (unsigned y = r->top; y <= r->bottom; ++y) {
        uint8_t *row = io->dst + 2 * ((size_t)y * jd->width + r->left);
        for (unsigned x = r->left; x <= r->right; ++x, px += 3, row += 2) {
            uint16_t color = pack_rgb565(px[0], px[1], px[2]);
            memcpy(row, &color, sizeof color);
        }
    }
    return 1;
}

static bool cover_decode(const uint8_t *src, size_t len, uint8_t *dst,
                         size_t cap, uint16_t *w, uint16_t *h)
{
    if (!src || !dst || len < 4 || src[0] != 0xff || src[1] != 0xd8)
        return false;
    struct cover_io io = {src, len, dst};
    JDEC jd = {0};
    void *pool = malloc(8192);
    if (!pool) return false;
    bool ok = jd_prepare(&jd, cover_read, pool, 8192, &io) == JDR_OK &&
              jd.width && jd.height && jd.width <= cap / 2 / jd.height &&
              jd_decomp(&jd, cover_write, 0) == JDR_OK;
    if (ok) {
        if (w) *w = jd.width;
        if (h) *h = jd.height;
    }
    free(pool);
    return ok;
}

esp_err_t img_jpeg_init(void)
{
    return ESP_OK;
}

void *img_jpeg_alloc_rgb565(size_t bytes)
{
    return malloc(bytes);
}

void *img_jpeg_alloc_encoded(size_t bytes)
{
    return malloc(bytes);
}

bool img_jpeg_decode_rgb565(const uint8_t *src, size_t len,
                            uint8_t *dst, size_t dst_cap,
                            uint16_t *out_w, uint16_t *out_h)
{
#ifdef RPI_HAVE_FFMPEG
    if (!src || len == 0 || !dst || dst_cap == 0) return false;

    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_MJPEG);
    if (!codec) return cover_decode(src, len, dst, dst_cap, out_w, out_h);

    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    if (!ctx) return false;

    bool ok = false;
    AVPacket *pkt = av_packet_alloc();
    AVFrame  *frm = av_frame_alloc();
    if (pkt && frm && avcodec_open2(ctx, codec, NULL) == 0) {
        pkt->data = (uint8_t *)src;
        pkt->size = (int)len;
        if (avcodec_send_packet(ctx, pkt) == 0 && avcodec_receive_frame(ctx, frm) == 0) {
            int w = frm->width;
            int h = frm->height;
            size_t need = (size_t)w * (size_t)h * 2U;
            if (w > 0 && h > 0 && need <= dst_cap) {
                uint16_t *out = (uint16_t *)dst;
                int sub_x = 1, sub_y = 1;
                if (frm->format == AV_PIX_FMT_YUVJ422P || frm->format == AV_PIX_FMT_YUV422P) {
                    sub_x = 1; sub_y = 0;
                } else if (frm->format == AV_PIX_FMT_YUVJ444P || frm->format == AV_PIX_FMT_YUV444P) {
                    sub_x = 0; sub_y = 0;
                }
                bool has_uv = (frm->data[1] != NULL && frm->data[2] != NULL);
                for (int y = 0; y < h; y++) {
                    const uint8_t *yr = frm->data[0] + y * frm->linesize[0];
                    const uint8_t *ur = has_uv ? (frm->data[1] + (y >> sub_y) * frm->linesize[1]) : NULL;
                    const uint8_t *vr = has_uv ? (frm->data[2] + (y >> sub_y) * frm->linesize[2]) : NULL;
                    uint16_t *row = out + y * w;
                    for (int x = 0; x < w; x++) {
                        int Y = yr[x];
                        int U = has_uv ? ((int)ur[x >> sub_x] - 128) : 0;
                        int V = has_uv ? ((int)vr[x >> sub_x] - 128) : 0;
                        uint8_t r = clamp_u8(Y + ((359 * V) >> 8));
                        uint8_t g = clamp_u8(Y - ((88 * U + 183 * V) >> 8));
                        uint8_t b = clamp_u8(Y + ((454 * U) >> 8));
                        row[x] = pack_rgb565(r, g, b);
                    }
                }
                if (out_w) *out_w = (uint16_t)w;
                if (out_h) *out_h = (uint16_t)h;
                ok = true;
            }
        }
    }

    if (frm) av_frame_free(&frm);
    if (pkt) av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    return ok;
#else
    return cover_decode(src, len, dst, dst_cap, out_w, out_h);
#endif
}

bool img_jpeg_encode_rgb565(const uint8_t *src, uint16_t w, uint16_t h,
                            int quality, uint8_t *dst, size_t dst_cap,
                            size_t *out_len)
{
    (void)src; (void)w; (void)h; (void)quality; (void)dst; (void)dst_cap; (void)out_len;
    return false;
}
