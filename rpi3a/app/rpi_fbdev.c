#include "debug_overlay.h"
#include "rpi_fbdev.h"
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
static volatile bool s_video_active = false;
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
        s_rgb565_lut[px] = 0xFF000000U | (r << 16) | (g << 8) | b;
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

    s_xres     = vinfo.xres;
    s_yres     = vinfo.yres;
    s_bpp      = vinfo.bits_per_pixel;
    s_line_len = finfo.line_length;
    s_fb_size  = finfo.smem_len;

    fprintf(stderr, "rpi_fbdev: %s %ux%u %ubpp stride=%u smem=%zu\n",
            fb_path, s_xres, s_yres, s_bpp, s_line_len, s_fb_size);

    if (s_bpp != 32) {
        fprintf(stderr, "rpi_fbdev: expected 32 bpp framebuffer, got %u\n", s_bpp);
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
        uint32_t row_buf[LV_HOR_RES_MAX];

        if (!flip) {
            for (int32_t y = y1; y <= y2; y++) {
                uint32_t *dst = (uint32_t *)(s_fb_mem + (size_t)y * s_line_len) + x1;
#if LV_COLOR_DEPTH == 16
                for (int32_t i = 0; i < copy_w; i++) {
                    row_buf[i] = s_rgb565_lut[src[i].full];
                }
                memcpy(dst, row_buf, (size_t)copy_w * sizeof(uint32_t));
#else
                memcpy(dst, src, (size_t)copy_w * sizeof(uint32_t));
#endif
                src += act_w;
            }
        } else {
            int32_t max_x = (int32_t)s_xres - 1;
            int32_t max_y = (int32_t)s_yres - 1;
            int32_t dst_x0 = max_x - x2;
            for (int32_t y = y1; y <= y2; y++) {
                uint32_t *dst = (uint32_t *)(s_fb_mem + (size_t)(max_y - y) * s_line_len) + dst_x0;
#if LV_COLOR_DEPTH == 16
                for (int32_t i = 0; i < copy_w; i++) {
                    row_buf[copy_w - 1 - i] = s_rgb565_lut[src[i].full];
                }
#else
                for (int32_t i = 0; i < copy_w; i++) {
                    row_buf[copy_w - 1 - i] = src[i].full;
                }
#endif
                memcpy(dst, row_buf, (size_t)copy_w * sizeof(uint32_t));
                src += act_w;
            }
        }
    }

    if (lv_disp_flush_is_last(drv)) {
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
    size_t px_count = (size_t)s_xres * (size_t)s_yres;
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

bool rpi_fbdev_present_video(const uint32_t *pixels, uint32_t w, uint32_t h)
{
    if (!pixels || !s_fb_mem || !w || !h || !s_xres || !s_yres || !s_video_active ||
        s_line_len < (uint64_t)s_xres*4 || (uint64_t)s_line_len*s_yres > s_fb_size) return false;
    for (uint32_t y=0; y<s_yres; ++y) {
        if (!s_video_active) return false;
        uint32_t *dst=(uint32_t *)(s_fb_mem+(size_t)y*s_line_len);
        const uint32_t *src=pixels+(size_t)((uint64_t)y*h/s_yres)*w;
        if (w == s_xres) memcpy(dst,src,w*4u);
        else for (uint32_t x=0; x<s_xres; ++x) dst[x]=src[(uint64_t)x*w/s_xres];
    }
    return true;
}

void rpi_fbdev_set_video_active(bool active)
{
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
