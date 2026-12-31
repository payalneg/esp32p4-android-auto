#ifdef __ARM_NEON
#include <arm_neon.h>
#endif
#include "debug_overlay.h"
#include "rpi_fbdev.h"
#include "rpi_fbdev_geometry.h"
#include "nav_screen.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static int      s_fb_fd = -1;
static int      s_tty_fd = -1;
static uint8_t *s_fb_mem = NULL;
static size_t   s_fb_size = 0;
static uint32_t s_xres = 800;
static uint32_t s_yres = 480;
static uint32_t s_bpp = 32;
static uint32_t s_line_len = 3200;
static uint32_t s_phys_w, s_phys_h, s_xoffset, s_yoffset;
static bool s_portrait;
static struct fb_var_screeninfo s_vinfo;
static uint32_t pack_channel(unsigned x, struct fb_bitfield f) {
    if (!f.length || f.length > 8 || f.offset + f.length > 32 || f.msb_right) return 0;
    return ((x*((1u<<f.length)-1u)+127u)/255u)<<f.offset;
}
static volatile bool s_video_active = false;
static bool s_video_pan_needed = true;
static volatile bool s_flip = false;

static lv_disp_draw_buf_t s_draw_buf;
static lv_disp_drv_t      s_disp_drv;
static lv_color_t        *s_buf1 = NULL;
static lv_color_t        *s_buf2 = NULL;
static uint32_t           s_rgb565_lut[65536];
static bool               s_lut_ready = false;
static volatile uint32_t  s_frame_count = 0;

static void init_rgb565_lut(void)
{
    if (s_lut_ready) return;
    for (uint32_t px = 0; px < 65536U; px++) {
        uint32_t r5 = (px >> 11) & 0x1FU;
        uint32_t g6 = (px >> 5)  & 0x3FU;
        uint32_t b5 =  px        & 0x1FU;
        uint32_t r  = (r5 << 3) | (r5 >> 2);
        uint32_t g  = (g6 << 2) | (g6 >> 4);
        uint32_t b  = (b5 << 3) | (b5 >> 2);
        s_rgb565_lut[px] = pack_channel(r,s_vinfo.red) | pack_channel(g,s_vinfo.green) | pack_channel(b,s_vinfo.blue) | pack_channel(255,s_vinfo.transp);
    }
    s_lut_ready = true;
}

bool rpi_fbdev_init(const char *fb_path)
{
    if (!fb_path || !*fb_path) {
        fb_path = "/dev/fb0";
    }

    s_fb_fd = open(fb_path, O_RDWR | O_CLOEXEC);
    if (s_fb_fd < 0) {
        fprintf(stderr, "rpi_fbdev: open(%s) failed: %s\n", fb_path, strerror(errno));
        return false;
    }

    struct fb_fix_screeninfo finfo;
    struct fb_var_screeninfo vinfo;
    if (ioctl(s_fb_fd, FBIOGET_FSCREENINFO, &finfo) < 0 ||
        ioctl(s_fb_fd, FBIOGET_VSCREENINFO, &vinfo) < 0) {
        fprintf(stderr, "rpi_fbdev: ioctl FBIOGET_* failed: %s\n", strerror(errno));
        close(s_fb_fd);
        s_fb_fd = -1;
        return false;
    }

    s_phys_w = vinfo.xres;
    s_phys_h = vinfo.yres;
    s_xoffset = vinfo.xoffset;
    s_yoffset = vinfo.yoffset;
    s_vinfo = vinfo;
    s_portrait = s_phys_h > s_phys_w;
    s_xres = 800;
    s_yres = 480;
    s_bpp      = vinfo.bits_per_pixel;
    s_line_len = finfo.line_length;
    s_fb_size  = finfo.smem_len;

    fprintf(stderr, "rpi_fbdev: %s %ux%u %ubpp stride=%u smem=%zu\n",
            fb_path, s_phys_w, s_phys_h, s_bpp, s_line_len, s_fb_size);

    if (s_bpp != 32 || (s_portrait ? (s_phys_w < 480 || s_phys_h < 800) : (s_phys_w < 800 || s_phys_h < 480)) || (uint64_t)(s_xoffset+s_phys_w)*4>s_line_len || (uint64_t)(s_yoffset+s_phys_h-1)*s_line_len+(uint64_t)(s_xoffset+s_phys_w)*4>s_fb_size) {
        fprintf(stderr, "TF811 fbdev: unsupported geometry or pixel format (%u bpp)\n", s_bpp);
        close(s_fb_fd);
        s_fb_fd = -1;
        return false;
    }

    s_fb_mem = (uint8_t *)mmap(NULL, s_fb_size, PROT_READ | PROT_WRITE, MAP_SHARED, s_fb_fd, 0);
    if (s_fb_mem == MAP_FAILED) {
        fprintf(stderr, "rpi_fbdev: mmap(%zu) failed: %s\n", s_fb_size, strerror(errno));
        s_fb_mem = NULL;
        close(s_fb_fd);
        s_fb_fd = -1;
        return false;
    }

    /* Switch tty1 into KD_GRAPHICS so fbcon never flashes terminal text over LVGL. */
    s_tty_fd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
    if (s_tty_fd >= 0) {
        if (ioctl(s_tty_fd, KDSETMODE, KD_GRAPHICS) == 0) {
            fprintf(stderr, "rpi_fbdev: /dev/tty1 locked to KD_GRAPHICS\n");
        } else {
            close(s_tty_fd);
            s_tty_fd = -1;
        }
    }

    /* Clear framebuffer to black so boot text does not linger at the edges. */
    memset(s_fb_mem, 0, s_fb_size);
    init_rgb565_lut();
    ioctl(s_fb_fd, FBIOBLANK, FB_BLANK_UNBLANK);
    return true;
}

void rpi_fbdev_deinit(void)
{
    free(s_buf1);
    free(s_buf2);
    s_buf1 = NULL;
    s_buf2 = NULL;

    if (s_fb_mem) {
        munmap(s_fb_mem, s_fb_size);
        s_fb_mem = NULL;
    }
    if (s_fb_fd >= 0) {
        close(s_fb_fd);
        s_fb_fd = -1;
    }
    if (s_tty_fd >= 0) {
        ioctl(s_tty_fd, KDSETMODE, KD_TEXT);
        close(s_tty_fd);
        s_tty_fd = -1;
    }
}

static inline uint32_t rgb565_to_xrgb8888(uint16_t px)
{
    uint32_t r5 = (px >> 11) & 0x1FU;
    uint32_t g6 = (px >> 5)  & 0x3FU;
    uint32_t b5 =  px        & 0x1FU;
    uint32_t r  = (r5 << 3) | (r5 >> 2);
    uint32_t g  = (g6 << 2) | (g6 >> 4);
    uint32_t b  = (b5 << 3) | (b5 >> 2);
    return 0xFF000000U | (r << 16) | (g << 8) | b;
}

static void fbdev_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_p)
{
    if (!s_fb_mem || s_video_active) {
        lv_disp_flush_ready(drv);
        return;
    }

    int32_t x1 = area->x1 < 0 ? 0 : area->x1;
    int32_t y1 = area->y1 < 0 ? 0 : area->y1;
    int32_t x2 = area->x2 >= (int32_t)s_xres ? (int32_t)s_xres - 1 : area->x2;
    int32_t y2 = area->y2 >= (int32_t)s_yres ? (int32_t)s_yres - 1 : area->y2;

    if (x1 <= x2 && y1 <= y2) {
        int32_t act_w  = area->x2 - area->x1 + 1;
        int32_t copy_w = x2 - x1 + 1;
        const lv_color_t *src = color_p + (y1 - area->y1) * act_w + (x1 - area->x1);
        bool flip = s_flip;
        for (int32_t y=y1; y<=y2; y++) {
            for (int32_t i=0; i<copy_w; i++) {
                unsigned lx=(unsigned)(x1+i), ly=(unsigned)y;
                if (flip) { lx=799-lx; ly=479-ly; }
                uint32_t px, py;
                rpi_fbdev_map_pixel(lx, ly, s_xres, s_yres, s_phys_w, s_phys_h, s_portrait, &px, &py);
                uint32_t *dst=(uint32_t*)(s_fb_mem+(size_t)(py+s_yoffset)*s_line_len)+(px+s_xoffset);
                *dst=s_rgb565_lut[src[i].full];
            }
            src+=act_w;
        }
    }

    if (lv_disp_flush_is_last(drv)) {
        static bool pan_warned = false;
        if (ioctl(s_fb_fd, FBIOPAN_DISPLAY, &s_vinfo) < 0 && !pan_warned) {
            perror("TF811 FBIOPAN_DISPLAY");
            pan_warned = true;
        }
        s_frame_count++;
        debug_overlay_note_ui_frame();
    }
    lv_disp_flush_ready(drv);
    if (nav_screen_active()) {
        nav_screen_refresh_complete();
    }
}

lv_disp_t *rpi_fbdev_register_lvgl(void)
{
    /* Full-frame double buffering in RAM for tear-free partial & full redraws. */
    size_t px_count = (size_t)s_xres * 48u; /* 64 MiB RAM: strip buffers */
    s_buf1 = (lv_color_t *)malloc(px_count * sizeof(lv_color_t));
    s_buf2 = (lv_color_t *)malloc(px_count * sizeof(lv_color_t));
    if (!s_buf1 || !s_buf2) {
        fprintf(stderr, "rpi_fbdev: failed to allocate draw buffers\n");
        return NULL;
    }

    lv_disp_draw_buf_init(&s_draw_buf, s_buf1, s_buf2, (uint32_t)px_count);

    lv_disp_drv_init(&s_disp_drv);
    s_disp_drv.hor_res  = (lv_coord_t)s_xres;
    s_disp_drv.ver_res  = (lv_coord_t)s_yres;
    s_disp_drv.flush_cb = fbdev_flush_cb;
    s_disp_drv.draw_buf = &s_draw_buf;

    return lv_disp_drv_register(&s_disp_drv);
}

uint8_t *rpi_fbdev_get_mem(uint32_t *out_w, uint32_t *out_h, uint32_t *out_stride)
{
    if (out_w) *out_w = s_xres;
    if (out_h) *out_h = s_yres;
    if (out_stride) *out_stride = s_line_len;
    return s_fb_mem;
}

bool tf811_cw_supported(void)
{
    return s_fb_mem && s_portrait && s_phys_w==480 && s_phys_h==854 &&
           !s_xoffset && !s_yoffset && s_line_len==1920 && s_fb_size>=854*1920 &&
           s_vinfo.red.offset==16 && s_vinfo.green.offset==8 && s_vinfo.blue.offset==0 &&
           s_vinfo.red.length==8 && s_vinfo.green.length==8 && s_vinfo.blue.length==8;
}
bool tf811_present_cw(const uint32_t *pixels)
{
    if (!tf811_cw_supported() || !s_video_active) return false;
    memcpy(s_fb_mem+27*1920,pixels,800*1920);
    if (s_video_pan_needed && ioctl(s_fb_fd,FBIOPAN_DISPLAY,&s_vinfo)==0)
        s_video_pan_needed=false;
    return s_video_active;
}

bool rpi_fbdev_present_video(const uint32_t *pixels, uint32_t w, uint32_t h)
{
    if (!pixels || !s_fb_mem || w != s_xres || h != s_yres || !s_video_active) return false;
    const bool native_xrgb = s_vinfo.red.offset == 16 && s_vinfo.red.length == 8 &&
        s_vinfo.green.offset == 8 && s_vinfo.green.length == 8 &&
        s_vinfo.blue.offset == 0 && s_vinfo.blue.length == 8 &&
        (s_vinfo.transp.length == 0 || (s_vinfo.transp.offset == 24 && s_vinfo.transp.length == 8));
    /* Physical rows are contiguous; portrait source is traversed by column. */
    const uint32_t copy_w = s_portrait ? h : w;
    const uint32_t copy_h = s_portrait ? w : h;
    const uint32_t ox = (s_phys_w - copy_w) / 2, oy = (s_phys_h - copy_h) / 2;
    if (native_xrgb && s_portrait) {
        /* Transpose small cache-resident tiles, then write contiguous runs to
         * the framebuffer (rather than cold 3200-byte-stride source reads). */
#ifdef __ARM_NEON
        if (!(copy_w%16) && !(copy_h%16)) {
        /* NEON 4x4 transpose. Read the source bottom-up. Finish each
         * 64-byte run before moving to the next output cache line. */
        for (unsigned py=0; py<copy_h; py+=16) {
            if (!s_video_active) return false;
            for (unsigned px=0; px<copy_w; px+=16)
                for (unsigned j=py; j<py+16; j+=4)
                    for (unsigned i=px; i<px+16; i+=4) {
                        const uint32_t *p=pixels+(h-1-i)*w+j;
                        uint32x4x2_t a=vtrnq_u32(vld1q_u32(p),vld1q_u32(p-w));
                        uint32x4x2_t b=vtrnq_u32(vld1q_u32(p-2*w),vld1q_u32(p-3*w));
                        uint8_t *q=s_fb_mem+(size_t)(j+oy+s_yoffset)*s_line_len+4*(ox+s_xoffset+i);
                        vst1q_u32((uint32_t*)q,vcombine_u32(vget_low_u32(a.val[0]),vget_low_u32(b.val[0])));
                        vst1q_u32((uint32_t*)(q+s_line_len),vcombine_u32(vget_low_u32(a.val[1]),vget_low_u32(b.val[1])));
                        vst1q_u32((uint32_t*)(q+2*s_line_len),vcombine_u32(vget_high_u32(a.val[0]),vget_high_u32(b.val[0])));
                        vst1q_u32((uint32_t*)(q+3*s_line_len),vcombine_u32(vget_high_u32(a.val[1]),vget_high_u32(b.val[1])));
                    }
        }
        } else
#endif
        {
        enum { TILE=8, WIDTH=480 };
        uint32_t tile[TILE][WIDTH] __attribute__((aligned(64)));
        for(uint32_t py=0;py<copy_h;py+=TILE) {
            if(!s_video_active)return false;
            uint32_t nh=copy_h-py<TILE?copy_h-py:TILE;
            for(uint32_t px=0;px<copy_w;px++) {
                const uint32_t *src=pixels+(h-1-px)*w+py;
                for(uint32_t y=0;y<nh;y++)tile[y][px]=src[y];
            }
            for(uint32_t y=0;y<nh;y++) {
                uint32_t *dst=(uint32_t*)(s_fb_mem+(size_t)(py+y+oy+s_yoffset)*s_line_len)+ox+s_xoffset;
                memcpy(dst,tile[y],copy_w*4);
            }
        }
        }
    } else for (uint32_t py = 0; py < copy_h; ++py) {
        if (!s_video_active) return false;
        uint32_t *dst = (uint32_t *)(s_fb_mem + (size_t)(py+oy+s_yoffset)*s_line_len) + ox+s_xoffset;
        if(native_xrgb && !s_portrait){memcpy(dst,pixels+(size_t)py*w,copy_w*4);continue;}
        for (uint32_t px = 0; px < copy_w; ++px) {
            uint32_t c = pixels[rpi_fbdev_source_index(px,py,w,h,s_portrait)];
            dst[px] = native_xrgb ? c :
                pack_channel((c>>16)&255,s_vinfo.red) | pack_channel((c>>8)&255,s_vinfo.green) |
                pack_channel(c&255,s_vinfo.blue) | pack_channel(255,s_vinfo.transp);
        }
    }
    if (!s_video_active) return false;
    /* f800 DRM uses direct GEM DMA fbdev (no dirty/shadow buffer); scanout
     * already references this mapping. Re-commit only on entering video,
     * not every frame: redundant pan may wait an entire vblank. */
    if(s_video_pan_needed) {
        if(ioctl(s_fb_fd, FBIOPAN_DISPLAY, &s_vinfo)==0)s_video_pan_needed=false;
    }
    return true;
}

void rpi_fbdev_set_video_active(bool active)
{
    if(active && !s_video_active)s_video_pan_needed=true;
    s_video_active = active;
}

bool rpi_fbdev_is_video_active(void)
{
    return s_video_active;
}

void rpi_fbdev_set_flip(bool flip)
{
    if (s_flip != flip) {
        s_flip = flip;
        lv_obj_t *scr = lv_scr_act();
        if (scr) lv_obj_invalidate(scr);
        lv_obj_t *top = lv_layer_top();
        if (top) lv_obj_invalidate(top);
    }
}

bool rpi_fbdev_get_flip(void)
{
    return s_flip;
}

uint32_t rpi_fbdev_take_frame_count(void)
{
    uint32_t n = s_frame_count;
    s_frame_count = 0;
    return n;
}
