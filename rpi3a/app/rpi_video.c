#include "display_video.h"
#include "debug_overlay.h"
#include "rpi_tick.h"
#include "rpi_aa_overlay.h"
#include "rpi_fbdev.h"
#include "rpi_video_planes.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#define HAVE_YUV_NEON 1
#endif

static inline uint8_t clamp_u8(int v)
{
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

#ifdef HAVE_YUV_NEON
/* Eight pixels, exact BT.601 integer coefficients, saturating lanes. */
static inline uint8x8_t color8(int16x8_t y, int16x8_t u, int16x8_t v, int uc, int vc)
{
    int32x4_t a=vmull_n_s16(vget_low_s16(y),298), b=vmull_n_s16(vget_high_s16(y),298);
    a=vaddq_s32(a,vdupq_n_s32(128)); b=vaddq_s32(b,vdupq_n_s32(128));
    if(uc){a=vmlal_n_s16(a,vget_low_s16(u),uc);b=vmlal_n_s16(b,vget_high_s16(u),uc);}
    if(vc){a=vmlal_n_s16(a,vget_low_s16(v),vc);b=vmlal_n_s16(b,vget_high_s16(v),vc);}
    return vqmovun_s16(vcombine_s16(vshrn_n_s32(a,8),vshrn_n_s32(b,8)));
}
/* One chroma sample covers a 2x2 block. Multiply UV once per block;
 * use rounded narrowing instead of adding 128 to each channel. */
static inline uint8x8_t pack_chan(int32x4_t lo,int32x4_t hi,int32x4x2_t c)
{
    return vqmovun_s16(vcombine_s16(vrshrn_n_s32(vaddq_s32(lo,c.val[0]),8),
                                   vrshrn_n_s32(vaddq_s32(hi,c.val[1]),8)));
}
static inline void pair8(uint32_t *dst, int pitch, const uint8_t *ys,
                         const uint8_t *ys2, const uint8_t *us,const uint8_t *vs,
                         unsigned step,bool flip)
{
    uint8x8_t uv;
    if(step==1) {
        uint32_t a,b; memcpy(&a,us,4); memcpy(&b,vs,4);
        uv=vreinterpret_u8_u32(vset_lane_u32(b,vdup_n_u32(a),1));
    } else {
        bool vu=vs+1==us;
        uint8x8_t t=vld1_u8(vu?vs:us);
        uint8x8x2_t z=vuzp_u8(t,t);
        uv=vreinterpret_u8_u32(vzip_u32(vreinterpret_u32_u8(z.val[vu]),
                                         vreinterpret_u32_u8(z.val[!vu])).val[0]);
    }
    int16x8_t x=vreinterpretq_s16_u16(vsubl_u8(uv,vdup_n_u8(128)));
    int16x4_t u=vget_low_s16(x),v=vget_high_s16(x);
    int32x4_t r=vmull_n_s16(v,409),g=vmlal_n_s16(vmull_n_s16(u,-100),v,-208),b=vmull_n_s16(u,516);
    int32x4x2_t rr=vzipq_s32(r,r),gg=vzipq_s32(g,g),bb=vzipq_s32(b,b);
    for(int k=0;k<2;k++){
        int16x8_t y=vreinterpretq_s16_u16(vsubl_u8(vld1_u8(k?ys2:ys),vdup_n_u8(16)));
        int32x4_t lo=vmull_n_s16(vget_low_s16(y),298),hi=vmull_n_s16(vget_high_s16(y),298);
        uint8x8x4_t out;
        out.val[0]=pack_chan(lo,hi,bb);out.val[1]=pack_chan(lo,hi,gg);
        out.val[2]=pack_chan(lo,hi,rr);out.val[3]=vdup_n_u8(255);
        if(flip)for(unsigned j=0;j<3;j++)out.val[j]=vrev64_u8(out.val[j]);
        vst4_u8((uint8_t*)(dst+k*pitch),out);
    }
}

static inline void yuv_row8(uint32_t *dst, const uint8_t *ys, const uint8_t *us,const uint8_t *vs, unsigned step,bool flip)
{
    uint8x8_t uu,vv;
    if(step==2 && (us+1==vs || vs+1==us)) {
        bool vu=vs+1==us;
        uint8x8_t uv=vld1_u8(vu?vs:us);
        uint8x8x2_t split=vuzp_u8(uv,uv);
        uint8x8_t u0=split.val[vu?1:0],v0=split.val[vu?0:1];
        uu=vzip_u8(u0,u0).val[0];vv=vzip_u8(v0,v0).val[0];
    } else if(step==1) {
        uint32_t u0,v0;memcpy(&u0,us,4);memcpy(&v0,vs,4);
        uint8x8_t ub=vcreate_u8((uint64_t)u0),vb=vcreate_u8((uint64_t)v0);
        uu=vzip_u8(ub,ub).val[0];vv=vzip_u8(vb,vb).val[0];
    } else {
        uint8_t uc[8],vc[8];
        for(unsigned i=0;i<4;i++){uc[2*i]=uc[2*i+1]=us[i*step];vc[2*i]=vc[2*i+1]=vs[i*step];}
        uu=vld1_u8(uc);vv=vld1_u8(vc);
    }
    int16x8_t y=vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(ys))),vdupq_n_s16(16));
    int16x8_t u=vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(uu)),vdupq_n_s16(128));
    int16x8_t v=vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vv)),vdupq_n_s16(128));
    uint8x8x4_t out;out.val[0]=color8(y,u,v,516,0);out.val[1]=color8(y,u,v,-100,-208);out.val[2]=color8(y,u,v,0,409);out.val[3]=vdup_n_u8(255);
    if(flip)for(unsigned j=0;j<3;j++)out.val[j]=vrev64_u8(out.val[j]);
    vst4_u8((uint8_t*)dst,out);
}
#endif

esp_err_t display_video_init(void)
{
    return ESP_OK;
}

/* Offscreen staging framebuffer so YUV420 + AA HUD overlay are composited in RAM
 * and copied to /dev/fb0 in one shot (eliminates HUD flicker during LCD scanout).
 * s_last_video_fb holds the clean video frame so the top-swipe bar can appear/hide
 * instantaneously even when Android Auto isn't pushing new video frames. */
static pthread_mutex_t s_video_mtx = PTHREAD_MUTEX_INITIALIZER;
static uint32_t s_last_video_fb[800 * 480];
static aa_overlay_backup_t s_backup;
static bool     s_have_last_video = false;
static uint32_t s_last_present_ms;
static atomic_bool s_overlay_dirty = false;

#ifdef TF811_PORT
#include "pal_tf811_g2d.h"
extern bool tf811_cw_supported(void);
extern bool tf811_present_cw(const uint32_t *);
#endif
static bool present_last(void)
{
#ifdef TF811_PORT
    if (s_backup.portrait) return tf811_present_cw(s_last_video_fb);
#endif
    return rpi_fbdev_present_video(s_last_video_fb,800,480);
}

void debug_overlay_refresh_projection(void)
{
    if (!rpi_fbdev_is_video_active() || pthread_mutex_trylock(&s_video_mtx)) return;
    if (s_have_last_video && rpi_fbdev_is_video_active() && rpi_tick_ms() - s_last_present_ms >= 1000u) {
        rpi_aa_overlay_save_draw(s_last_video_fb, &s_backup);
        present_last();
        rpi_aa_overlay_restore(s_last_video_fb, &s_backup);
    }
    pthread_mutex_unlock(&s_video_mtx);
}

// Let the swipe controls draw before the first picture, even on decoder failure.
void rpi_video_begin_session(void)
{
    pthread_mutex_lock(&s_video_mtx);
    memset(s_last_video_fb, 0, sizeof s_last_video_fb);
    s_backup.portrait = false;
    s_have_last_video = true;
    pthread_mutex_unlock(&s_video_mtx);
}

void rpi_video_refresh_overlay(void)
{
    if (!rpi_fbdev_is_video_active()) return;
    atomic_store(&s_overlay_dirty, true);
    /* Never stall the touch/UI thread behind a 25-30ms video frame decode+G2D.
     * If the decoder thread holds s_video_mtx, it will pick up s_overlay_dirty
     * immediately before releasing the mutex. */
    if (pthread_mutex_trylock(&s_video_mtx) != 0) return;
    atomic_store(&s_overlay_dirty, false);
    if (s_have_last_video && rpi_fbdev_is_video_active()) {
        rpi_aa_overlay_save_draw(s_last_video_fb, &s_backup);
        present_last();
        rpi_aa_overlay_restore(s_last_video_fb, &s_backup);
    }
    pthread_mutex_unlock(&s_video_mtx);
}

/* Fast integer BT.601 I420 (YUV420 planar) -> 32-bit XRGB8888 blit via staging buffer. */
esp_err_t rpi_video_show_yuv420_planes(const uint8_t *y_plane,const uint8_t *u_plane,const uint8_t *v_plane,
        unsigned y_stride,unsigned u_stride,unsigned v_stride,unsigned uv_step,unsigned src_w,unsigned src_h)
{
    if (!rpi_fbdev_is_video_active()) {
        return ESP_OK;
    }
    if (!y_plane || !u_plane || !v_plane || !src_w || !src_h || (src_w&1) || (src_h&1) || (uv_step!=1 && uv_step!=2)) {
        return ESP_ERR_INVALID_ARG;
    }

    const uint32_t dst_w = 800, dst_h = 480, stride = 800 * 4;
    pthread_mutex_lock(&s_video_mtx);
    uint8_t *target = (uint8_t *)s_last_video_fb;

    bool flip = rpi_fbdev_get_flip();
    uint32_t t0 = rpi_tick_ms();
    uint16_t xmap[800];
    if(src_w!=dst_w)for(unsigned x=0;x<dst_w;x++)xmap[x]=(uint16_t)((x*src_w)/dst_w);
#ifdef HAVE_YUV_NEON
    /* V4L2 capture planes can be mapped uncached. Read each line in bulk,
     * then do vector work on hot cached stack data. Reuse chroma for 2 rows. */
    uint8_t ycache[1600] __attribute__((aligned(64))), uvcache[800] __attribute__((aligned(64)));
    uint8_t ucache[400] __attribute__((aligned(64))), vcache[400] __attribute__((aligned(64)));
    unsigned cached_uv=UINT32_MAX;const uint8_t *cu=NULL,*cv=NULL;
#endif
    s_have_last_video=false;
    s_backup.portrait=false;
#ifdef TF811_PORT
    if (src_w==800 && src_h==480 && !flip && uv_step==2 && u_plane+1==v_plane && tf811_cw_supported())
        s_backup.portrait=g2d_frame(s_last_video_fb,y_plane,u_plane,y_stride,u_stride);
#endif
    if (!s_backup.portrait) for (uint32_t dy = 0; dy < dst_h; dy++) {
        if (!rpi_fbdev_is_video_active()) {
            pthread_mutex_unlock(&s_video_mtx);
            return ESP_OK;
        }
        uint32_t sy = (dy * src_h) / dst_h;
        const uint8_t *y_row = y_plane + sy * y_stride;
        const uint8_t *u_row = u_plane + (sy >> 1) * u_stride;
        const uint8_t *v_row = v_plane + (sy >> 1) * v_stride;
        uint32_t out_y = flip ? (dst_h - 1U - dy) : dy;
        uint32_t *dst_row = (uint32_t *)(target + out_y * stride);

#ifdef HAVE_YUV_NEON
        if(src_w==dst_w) {
            memcpy(ycache,y_row,800);
            if(cached_uv!=(sy>>1)) {
                cached_uv=sy>>1;
                if(uv_step==2 && (u_row+1==v_row || v_row+1==u_row)) {
                    bool vu=v_row+1==u_row;
                    memcpy(uvcache,vu?v_row:u_row,800);
                    cu=uvcache+(vu?1:0);cv=uvcache+(vu?0:1);
                } else if(uv_step==1) {
                    memcpy(ucache,u_row,400);memcpy(vcache,v_row,400);cu=ucache;cv=vcache;
                } else {cu=u_row;cv=v_row;}
            }
            if (src_h==dst_h && !(dy&1) && (uv_step==1 ||
                (uv_step==2 && (cu+1==cv || cv+1==cu)))) {
                memcpy(ycache+800,y_row+y_stride,800);
                for(unsigned dx=0;dx<dst_w;dx+=8)
                    pair8(dst_row+(flip?dst_w-dx-8:dx),flip?-800:800,
                          ycache+dx,ycache+800+dx,cu+(dx/2)*uv_step,cv+(dx/2)*uv_step,uv_step,flip);
                dy++;
                continue;
            }
            for(unsigned dx=0;dx<dst_w;dx+=8)
                yuv_row8(dst_row+(flip?dst_w-dx-8:dx),ycache+dx,cu+(dx/2)*uv_step,cv+(dx/2)*uv_step,uv_step,flip);
            continue;
        }
#endif
        for (uint32_t dx = 0; dx < dst_w; dx++) {
            uint32_t sx = src_w==dst_w?dx:xmap[dx];
            int y = (int)y_row[sx] - 16;
            int u = (int)u_row[(sx >> 1)*uv_step] - 128;
            int v = (int)v_row[(sx >> 1)*uv_step] - 128;
            int c = 298 * y + 128;
            uint8_t r = clamp_u8((c + 409 * v) >> 8);
            uint8_t g = clamp_u8((c - 100 * u - 208 * v) >> 8);
            uint8_t b = clamp_u8((c + 516 * u) >> 8);
            uint32_t out_x = flip ? (dst_w - 1U - dx) : dx;
            dst_row[out_x] = 0xFF000000U | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
        }
    }

    uint32_t t1 = rpi_tick_ms();
    s_have_last_video = true;
    if (rpi_fbdev_is_video_active()) {
        atomic_store(&s_overlay_dirty, false);
        rpi_aa_overlay_save_draw(s_last_video_fb, &s_backup);
        uint32_t t2 = rpi_tick_ms();
        bool presented = present_last();
        rpi_aa_overlay_restore(s_last_video_fb, &s_backup);
        while (atomic_exchange(&s_overlay_dirty, false) && rpi_fbdev_is_video_active()) {
            rpi_aa_overlay_save_draw(s_last_video_fb, &s_backup);
            present_last();
            rpi_aa_overlay_restore(s_last_video_fb, &s_backup);
        }
        if (presented) {
            debug_overlay_note_video_frame();
            s_last_present_ms = rpi_tick_ms();
            static uint32_t count, sum_convert, sum_overlay, sum_present, report_start;
            if(!count)report_start=t0;
            count++;sum_convert+=t1-t0;sum_overlay+=t2-t1;sum_present+=s_last_present_ms-t2;
            uint32_t span=s_last_present_ms-report_start;
            if(span>=3000 && count) {
                fprintf(stderr,"rpi_video_perf: %.1f fps %ux%u step=%u %s, YUV %.1fms HUD %.1fms fb %.1fms\n",1000.0*count/(span?span:1),src_w,src_h,uv_step,s_backup.portrait?"G2D":"CPU",(double)sum_convert/count,(double)sum_overlay/count,(double)sum_present/count);
                count=sum_convert=sum_overlay=sum_present=0;
            }
        }
    }
    pthread_mutex_unlock(&s_video_mtx);

    return ESP_OK;
}

esp_err_t display_video_show_yuv420(const uint8_t *yuv,uint16_t w,uint16_t h)
{
    if(!yuv||!w||!h||(w&1)||(h&1))return ESP_ERR_INVALID_ARG;
    size_t y_size=(size_t)w*h;
    return rpi_video_show_yuv420_planes(yuv,yuv+y_size,yuv+y_size+y_size/4,w,w/2,w/2,1,w,h);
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
#ifdef TF811_PORT
    pthread_mutex_lock(&s_video_mtx);
    release_g2d();
    pthread_mutex_unlock(&s_video_mtx);
#endif
}
