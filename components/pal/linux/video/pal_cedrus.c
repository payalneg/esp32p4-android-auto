/* Linux PAL H.264 stateless backend. GStreamer owns V4L2 Request/DPB state.
 * No decoder state is retained between projection sessions. */
#include "pal_cedrus.h"
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

static uint64_t cedrus_mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

struct pal_cedrus {
    GstElement *pipe, *src, *sink;
    GstBus *bus;
    pal_cedrus_frame_fn frame;
    void *ctx;
    pthread_t output_thread;
    bool thread_started, async_enabled;
    atomic_bool stop, failed;
    atomic_uint pushed_vcl;
    uint32_t pulled;
    uint64_t report_us, sum_pipe_us;
    uint32_t report_cnt;
};
static bool present(pal_cedrus_t *d,GstSample *sample);
static void *output_worker(void *arg)
{
    pal_cedrus_t *d=arg;
    while(!atomic_load(&d->stop)) {
        GstSample *s=gst_app_sink_try_pull_sample(GST_APP_SINK(d->sink),50*GST_MSECOND);
        if(!s){if(gst_app_sink_is_eos(GST_APP_SINK(d->sink)))usleep(1000);continue;}
        bool ok=present(d,s);gst_sample_unref(s);
        if(!ok){atomic_store(&d->failed,true);break;}
    }
    return NULL;
}

static bool bus_ok(pal_cedrus_t *d)
{
    GstMessage *m = gst_bus_pop_filtered(d->bus, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    if (!m) return true;
    if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
        GError *err = NULL; gchar *detail = NULL;
        gst_message_parse_error(m, &err, &detail);
        fprintf(stderr, "pal_cedrus: %s (%s)\n", err ? err->message : "pipeline error", detail ? detail : "");
        g_clear_error(&err); g_free(detail);
    } else fprintf(stderr, "pal_cedrus: unexpected EOS\n");
    gst_message_unref(m);
    return false;
}
void pal_cedrus_destroy(pal_cedrus_t *d)
{
    if (!d) return;
    atomic_store(&d->stop,true);
    if(d->thread_started)pthread_join(d->output_thread,NULL);
    if (d->pipe) gst_element_set_state(d->pipe, GST_STATE_NULL);
    if (d->bus) gst_object_unref(d->bus);
    if (d->src) gst_object_unref(d->src);
    if (d->sink) gst_object_unref(d->sink);
    if (d->pipe) gst_object_unref(d->pipe);
    free(d);
}
pal_cedrus_t *pal_cedrus_create(pal_cedrus_frame_fn fn, void *ctx)
{
    if (!fn) return NULL;
    GError *err = NULL;
    if (!gst_init_check(NULL, NULL, &err)) { g_clear_error(&err); return NULL; }
    GstElementFactory *f = gst_element_factory_find("v4l2slh264dec");
    if (!f) { fprintf(stderr, "pal_cedrus: stateless H264 decoder unavailable\n"); return NULL; }
    gst_object_unref(f);
    pal_cedrus_t *d = calloc(1,sizeof(*d));
    if (!d) return NULL;
    d->frame=fn; d->ctx=ctx;
    atomic_init(&d->stop,false);atomic_init(&d->failed,false);atomic_init(&d->pushed_vcl,0);
    /* Older TF811 NOR launchers force the experimental asynchronous path.
     * Pace the phone's media ACKs on decoder output on this board. */
#ifndef TF811_PORT
    const char *async=getenv("VESC_CEDRUS_ASYNC");d->async_enabled=async && async[0]=='1' && !async[1];
#endif
    /* Raw system memory caps are required: the fbdev compositor maps the planes
     * synchronously. No software videoconvert element or extra I420 copy. */
    const char *desc = "appsrc name=src is-live=true do-timestamp=false format=time block=false max-bytes=524288 "
        "caps=video/x-h264,stream-format=byte-stream,alignment=au ! h264parse ! v4l2slh264dec compliance=flexible "
        "! video/x-raw,format=(string){NV12,NV21,I420,YV12} ! "
        "appsink name=sink sync=false async=false max-buffers=1 drop=true";
    d->pipe = gst_parse_launch(desc,&err);
    if (!d->pipe || err) {
        fprintf(stderr, "pal_cedrus: pipeline setup failed: %s\n",err?err->message:"");
        g_clear_error(&err); pal_cedrus_destroy(d); return NULL;
    }
    d->src=gst_bin_get_by_name(GST_BIN(d->pipe),"src");
    d->sink=gst_bin_get_by_name(GST_BIN(d->pipe),"sink");
    d->bus=gst_element_get_bus(d->pipe);
    if (!d->src || !d->sink || !d->bus || gst_element_set_state(d->pipe,GST_STATE_PLAYING)==GST_STATE_CHANGE_FAILURE) {
        pal_cedrus_destroy(d); return NULL;
    }
    if(d->async_enabled){
        g_object_set(d->sink,"max-buffers",1u,NULL);
        if(pthread_create(&d->output_thread,NULL,output_worker,d)!=0){pal_cedrus_destroy(d);return NULL;}
        d->thread_started=true;
    }
    fprintf(stderr,"pal_cedrus: V4L2 stateless H264 pipeline ready (%s)\n",d->async_enabled?"async experimental":"synchronous validated");
    return d;
}
static bool present(pal_cedrus_t *d, GstSample *sample)
{
    GstVideoInfo info;
    GstVideoFrame f;
    GstCaps *caps=gst_sample_get_caps(sample);
    if (!caps || !gst_video_info_from_caps(&info,caps) || !gst_video_frame_map(&f,&info,gst_sample_get_buffer(sample),GST_MAP_READ)) return false;
    unsigned w=GST_VIDEO_FRAME_WIDTH(&f),h=GST_VIDEO_FRAME_HEIGHT(&f);
    int ys=GST_VIDEO_FRAME_PLANE_STRIDE(&f,0), us=GST_VIDEO_FRAME_PLANE_STRIDE(&f,1), vs=us;
    const uint8_t *y=GST_VIDEO_FRAME_PLANE_DATA(&f,0), *u=GST_VIDEO_FRAME_PLANE_DATA(&f,1),*v=NULL;
    unsigned uv_step=1;
    GstVideoFormat fmt=GST_VIDEO_FRAME_FORMAT(&f);
    if (fmt==GST_VIDEO_FORMAT_NV12 || fmt==GST_VIDEO_FORMAT_NV21) {
        uv_step=2; v=u ? u+1 : NULL;
        if (fmt==GST_VIDEO_FORMAT_NV21) {const uint8_t *t=u;u=v;v=t;}
    } else if (fmt==GST_VIDEO_FORMAT_I420 || fmt==GST_VIDEO_FORMAT_YV12) {
        v=GST_VIDEO_FRAME_PLANE_DATA(&f,2); vs=GST_VIDEO_FRAME_PLANE_STRIDE(&f,2);
        if (fmt==GST_VIDEO_FORMAT_YV12) {const uint8_t *t=u;u=v;v=t;int st=us;us=vs;vs=st;}
    }
    bool ok=w>0&&h>0&&w<=2048&&h<=2048&&!(w&1)&&!(h&1)&&y&&u&&v&&ys>=(int)w&&us>=(int)(w/2*uv_step)&&vs>=(int)(w/2*uv_step);
    if (ok) {
        GstBuffer *buf = gst_sample_get_buffer(sample);
        GstClockTime pts = buf ? GST_BUFFER_PTS(buf) : GST_CLOCK_TIME_NONE;
        d->frame(d->ctx,y,u,v,(unsigned)ys,(unsigned)us,(unsigned)vs,uv_step,w,h);
        d->pulled++;
        uint64_t now = cedrus_mono_us();
        if (GST_CLOCK_TIME_IS_VALID(pts) && now * 1000ULL >= pts) {
            d->sum_pipe_us += now - (pts / 1000ULL);
            d->report_cnt++;
        }
        if (!d->report_us) d->report_us = now;
        if (now - d->report_us >= 3000000ULL && d->report_cnt) {
            uint32_t in_cnt = atomic_load(&d->pushed_vcl);
            int lag = (int)in_cnt - (int)d->pulled;
            fprintf(stderr, "pal_cedrus_perf: lag=%d frames pipe=%.1fms (in=%u out=%u)\n",
                    lag, (double)d->sum_pipe_us / (1000.0 * d->report_cnt),
                    in_cnt, d->pulled);
            d->report_us = now;
            d->sum_pipe_us = 0;
            d->report_cnt = 0;
        }
    }
    gst_video_frame_unmap(&f);
    return ok;
}
bool pal_cedrus_push(pal_cedrus_t *d,const uint8_t *au,size_t len)
{
    if(!d||!au||!len||len>1024*1024 || atomic_load(&d->failed) || !bus_ok(d)) return false;
    /* Backpressure applies to compressed data, not the slow framebuffer.
     * Never discard an arbitrary compressed AU; only appsink may discard an
     * obsolete decoded output frame. Keep the queue bounded during stalls. */
    for(unsigned n=0;gst_app_src_get_current_level_bytes(GST_APP_SRC(d->src))>524288;n++) {
        if(n>=50) { fprintf(stderr,"pal_cedrus: compressed queue stalled\n"); return false; }
        if(atomic_load(&d->failed) || !bus_ok(d))return false;
        usleep(2000);
    }
    bool vcl=false;for(size_t i=0;i+3<len;i++)if(au[i]==0&&au[i+1]==0&&au[i+2]==1){unsigned t=au[i+3]&31;if(t>=1&&t<=5){vcl=true;break;}}
    GstBuffer *b=gst_buffer_new_allocate(NULL,len,NULL);
    if(!b)return false;
    gst_buffer_fill(b,0,au,len);
    GST_BUFFER_PTS(b) = (GstClockTime)(cedrus_mono_us() * 1000ULL);
    if (vcl) atomic_fetch_add(&d->pushed_vcl, 1);
    if(gst_app_src_push_buffer(GST_APP_SRC(d->src),b)!=GST_FLOW_OK)return false;
    if(!d->async_enabled){
        GstSample *sample=gst_app_sink_try_pull_sample(GST_APP_SINK(d->sink),vcl?40*GST_MSECOND:0);
        while(sample){bool ok=present(d,sample);gst_sample_unref(sample);if(!ok)return false;sample=gst_app_sink_try_pull_sample(GST_APP_SINK(d->sink),0);}
    }
    return !atomic_load(&d->failed) && bus_ok(d);
}
