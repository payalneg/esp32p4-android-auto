#define _DEFAULT_SOURCE
#include "h264_pipe.h"
#include "display_video.h"
#include "rpi_fbdev.h"
#ifdef RPI_HAVE_GST_CEDRUS
#include "pal_cedrus.h"
#include "rpi_video_planes.h"
static pal_cedrus_t *s_cedrus;
static void cedrus_frame(void *ctx,const uint8_t *y,const uint8_t *u,const uint8_t *v,unsigned ys,unsigned us,unsigned vs,unsigned uv_step,unsigned w,unsigned h)
{ (void)ctx; rpi_video_show_yuv420_planes(y,u,v,ys,us,vs,uv_step,w,h); }
#endif

#include <pthread.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef RPI_HAVE_FFMPEG
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#endif

#define QUEUE_CAP 2

#ifdef RPI_HAVE_GST_CEDRUS
// Android may send SPS/PPS only once, long before a hardware failure.
static struct { uint8_t bytes[4096]; size_t len; } params[2];
static bool wait_idr;

static size_t start_code(const uint8_t *p, size_t n, size_t i)
{
    for (; i + 3 < n; ++i)
        if (!p[i] && !p[i+1] && p[i+2] == 1) return i;
    return n;
}

static bool remember_config(const uint8_t *p, size_t n)
{
    for (size_t i = start_code(p, n, 0); i < n;) {
        unsigned type = p[i+3] & 31;
        if (type >= 1 && type <= 5) return type == 5;
        size_t end = start_code(p, n, i+4);
        if (type == 7 || type == 8) {
            unsigned k = type - 7;
            size_t len = end - i;
            params[k].len = len <= sizeof params[k].bytes ? len : 0;
            memcpy(params[k].bytes, p+i, params[k].len);
        }
        i = end;
    }
    return false;
}
#endif

typedef struct {
    uint8_t           *data;
    size_t             len;
    h264_pipe_ack_cb_t ack_cb;
    void              *ack_ctx;
} h264_item_t;

static pthread_mutex_t s_q_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_q_not_empty = PTHREAD_COND_INITIALIZER;
static pthread_cond_t  s_q_not_full  = PTHREAD_COND_INITIALIZER;
static h264_item_t     s_queue[QUEUE_CAP];
static int             s_q_head = 0;
static int             s_q_tail = 0;
static int             s_q_count = 0;
static atomic_bool     s_inited = false;
static bool            s_dec_busy = false;
static pthread_mutex_t s_init_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_t       s_dec_tid;

#ifdef RPI_HAVE_FFMPEG
static AVCodecContext *s_ctx = NULL;
static AVFrame        *s_frame = NULL;
static AVPacket       *s_pkt = NULL;
static uint8_t        *s_i420_buf = NULL;
static size_t          s_i420_cap = 0;

static void present_avframe(const AVFrame *f)
{
    if (!f || f->width <= 0 || f->height <= 0) return;
    int w = f->width;
    int h = f->height;
    size_t y_sz  = (size_t)w * (size_t)h;
    size_t uv_sz = ((size_t)w / 2U) * ((size_t)h / 2U);
    size_t need  = y_sz + uv_sz * 2U;

    if (need > s_i420_cap) {
        uint8_t *nb = (uint8_t *)realloc(s_i420_buf, need);
        if (!nb) return;
        s_i420_buf = nb;
        s_i420_cap = need;
    }

    uint8_t *dst = s_i420_buf;
    for (int r = 0; r < h; r++) {
        memcpy(dst, f->data[0] + r * f->linesize[0], (size_t)w);
        dst += w;
    }
    int cw = w / 2;
    int ch = h / 2;
    if (f->format == AV_PIX_FMT_NV12 || f->format == AV_PIX_FMT_NV21) {
        uint8_t *dst_u = dst;
        uint8_t *dst_v = dst + (size_t)cw * (size_t)ch;
        bool swap_uv = (f->format == AV_PIX_FMT_NV21);
        for (int r = 0; r < ch; r++) {
            const uint8_t *uv = f->data[1] + r * f->linesize[1];
            for (int c = 0; c < cw; c++) {
                dst_u[c] = uv[c * 2 + (swap_uv ? 1 : 0)];
                dst_v[c] = uv[c * 2 + (swap_uv ? 0 : 1)];
            }
            dst_u += cw;
            dst_v += cw;
        }
    } else {
        for (int r = 0; r < ch; r++) {
            memcpy(dst, f->data[1] + r * f->linesize[1], (size_t)cw);
            dst += cw;
        }
        for (int r = 0; r < ch; r++) {
            memcpy(dst, f->data[2] + r * f->linesize[2], (size_t)cw);
            dst += cw;
        }
    }

    display_video_show_yuv420(s_i420_buf, (uint16_t)w, (uint16_t)h);
}
#endif

#ifdef RPI_HAVE_FFMPEG
static esp_err_t open_ffmpeg_decoder(void)
{
    if(s_ctx)return ESP_OK;
    bool hw_ok = false;
#ifndef RPI_HAVE_GST_CEDRUS
    const AVCodec *hw_codec = avcodec_find_decoder_by_name("h264_v4l2m2m");
    if (hw_codec) {
        AVCodecContext *hw_ctx = avcodec_alloc_context3(hw_codec);
        if (hw_ctx) {
            hw_ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
            if (avcodec_open2(hw_ctx, hw_codec, NULL) == 0) {
                s_ctx = hw_ctx;
                hw_ok = true;
                fprintf(stderr, "rpi_h264: HW VideoCore IV decoder (h264_v4l2m2m) initialized\n");
            } else {
                fprintf(stderr, "rpi_h264: h264_v4l2m2m open failed — falling back to SW H.264\n");
                avcodec_free_context(&hw_ctx);
            }
        }
    }

#endif
    if (!hw_ok) {
        const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
        if (!codec) {
            fprintf(stderr, "rpi_h264: H.264 decoder not found in libavcodec\n");
            return ESP_FAIL;
        }
        s_ctx = avcodec_alloc_context3(codec);
        if (!s_ctx) return ESP_ERR_NO_MEM;
        /* Cap to 3 decoder threads so 1 Cortex-A53 core stays free for SPI/MCP2515 CAN & BT/UI */
        s_ctx->thread_count = 3;
        s_ctx->thread_type  = FF_THREAD_SLICE;
        s_ctx->flags       |= AV_CODEC_FLAG_LOW_DELAY;
        if (avcodec_open2(s_ctx, codec, NULL) < 0) {
            fprintf(stderr, "rpi_h264: avcodec_open2 failed\n");
            avcodec_free_context(&s_ctx);
            return ESP_FAIL;
        }
        fprintf(stderr, "rpi_h264: SW FFmpeg H.264 decoder initialized (3-thread slice low-delay)\n");
    }
    s_frame = av_frame_alloc();
    s_pkt   = av_packet_alloc();

    if(!s_frame||!s_pkt){av_frame_free(&s_frame);av_packet_free(&s_pkt);avcodec_free_context(&s_ctx);return ESP_ERR_NO_MEM;}
    return ESP_OK;
}
#endif

static void *decoder_thread(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&s_q_mtx);
        while (s_q_count == 0) {
            pthread_cond_wait(&s_q_not_empty, &s_q_mtx);
        }
        h264_item_t item = s_queue[s_q_head];
        s_q_head = (s_q_head + 1) % QUEUE_CAP;
        s_q_count--;
        s_dec_busy = true;
        pthread_cond_signal(&s_q_not_full);
        pthread_mutex_unlock(&s_q_mtx);

#ifdef RPI_HAVE_GST_CEDRUS
        bool idr = (s_cedrus || wait_idr || !s_ctx) && remember_config(item.data, item.len);
        if(!s_cedrus && !s_ctx) s_cedrus=pal_cedrus_create(cedrus_frame,NULL);
        if(s_cedrus && item.data && item.len) {
            if(!pal_cedrus_push(s_cedrus,item.data,item.len)) {
                fprintf(stderr,"rpi_h264: Cedrus failed; fallback to FFmpeg on next IDR\n");
                wait_idr = true;
                pal_cedrus_destroy(s_cedrus);s_cedrus=NULL;open_ffmpeg_decoder();
            }
        }
        if(!s_cedrus && !s_ctx)open_ffmpeg_decoder();
#endif
#ifdef RPI_HAVE_FFMPEG
        size_t prefix = 0;
        bool submit = true;
#ifdef RPI_HAVE_GST_CEDRUS
        if (wait_idr) {
            submit = idr;
            prefix = params[0].len + params[1].len;
        }
#endif
        if (submit && s_ctx && s_pkt && s_frame && item.data && item.len > 0) {
            av_packet_unref(s_pkt);
            if (av_new_packet(s_pkt, (int)(item.len + prefix)) == 0) {
#ifdef RPI_HAVE_GST_CEDRUS
                if (wait_idr) {
                    memcpy(s_pkt->data, params[0].bytes, params[0].len);
                    memcpy(s_pkt->data + params[0].len, params[1].bytes, params[1].len);
                    wait_idr = false;
                }
#endif
                memcpy(s_pkt->data + prefix, item.data, item.len);
                if (avcodec_send_packet(s_ctx, s_pkt) == 0) {
                    while (avcodec_receive_frame(s_ctx, s_frame) == 0) {
                        present_avframe(s_frame);
                        av_frame_unref(s_frame);
                    }
                }
            }
        }
#endif
        free(item.data);
        if (item.ack_cb) {
            item.ack_cb(item.ack_ctx);
        }
        pthread_mutex_lock(&s_q_mtx);
        s_dec_busy = false;
        pthread_cond_broadcast(&s_q_not_full);
        pthread_mutex_unlock(&s_q_mtx);
    }
    return NULL;
}

static esp_err_t h264_pipe_init_impl(void)
{
    if (s_inited) return ESP_OK;

#ifdef RPI_HAVE_GST_CEDRUS
    s_cedrus=pal_cedrus_create(cedrus_frame,NULL);
    if(!s_cedrus) fprintf(stderr,"rpi_h264: Cedrus unavailable, using software\n");
#endif
#ifdef RPI_HAVE_FFMPEG
#ifdef RPI_HAVE_GST_CEDRUS
    if(!s_cedrus)
#endif
    { esp_err_t err=open_ffmpeg_decoder(); if(err!=ESP_OK)return err; }
#else
    fprintf(stderr,"rpi_h264: built without FFmpeg (stub mode)\n");
#endif

    if (pthread_create(&s_dec_tid, NULL, decoder_thread, NULL) != 0) {
        return ESP_FAIL;
    }
    pthread_detach(s_dec_tid);
    s_inited = true;
    return ESP_OK;
}

esp_err_t h264_pipe_init(void)
{
    pthread_mutex_lock(&s_init_mtx);
    esp_err_t rc=h264_pipe_init_impl();
    pthread_mutex_unlock(&s_init_mtx);
    return rc;
}

void rpi_h264_reset_session(void)
{
    if(!atomic_load(&s_inited))return;
    pthread_mutex_lock(&s_q_mtx);
    while(s_q_count || s_dec_busy)
        pthread_cond_wait(&s_q_not_full,&s_q_mtx);
#ifdef RPI_HAVE_GST_CEDRUS
    wait_idr = false;
    params[0].len = params[1].len = 0;
    if(s_cedrus){pal_cedrus_destroy(s_cedrus);s_cedrus=NULL;}
#endif
#ifdef RPI_HAVE_FFMPEG
    if (s_ctx) {
#ifdef RPI_HAVE_GST_CEDRUS
        /* Free SW fallback context so Cedrus HW decoder is retried next session. */
        av_frame_free(&s_frame);
        av_packet_free(&s_pkt);
        avcodec_free_context(&s_ctx);
#else
        avcodec_flush_buffers(s_ctx);
#endif
    }
#endif
    pthread_mutex_unlock(&s_q_mtx);
}

void h264_pipe_push(const uint8_t *data, size_t len,
                    h264_pipe_ack_cb_t ack_cb, void *ack_ctx)
{
    if (!s_inited) {
        if (ack_cb) ack_cb(ack_ctx);
        return;
    }

    uint8_t *copy = NULL;
    if (data && len > 0) {
        copy = (uint8_t *)malloc(len);
        if (copy) {
            memcpy(copy, data, len);
        }
    }

    pthread_mutex_lock(&s_q_mtx);
    while (s_q_count == QUEUE_CAP) {
        pthread_cond_wait(&s_q_not_full, &s_q_mtx);
    }
    s_queue[s_q_tail].data    = copy;
    s_queue[s_q_tail].len     = copy ? len : 0;
    s_queue[s_q_tail].ack_cb  = ack_cb;
    s_queue[s_q_tail].ack_ctx = ack_ctx;
    s_q_tail = (s_q_tail + 1) % QUEUE_CAP;
    s_q_count++;
    pthread_cond_signal(&s_q_not_empty);
    pthread_mutex_unlock(&s_q_mtx);
}
