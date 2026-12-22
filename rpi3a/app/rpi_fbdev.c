#include "rpi_fbdev.h"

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

static lv_disp_draw_buf_t s_draw_buf;
static lv_disp_drv_t      s_disp_drv;
static lv_color_t        *s_buf1 = NULL;
static lv_color_t        *s_buf2 = NULL;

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
        size_t  row_bytes = (size_t)copy_w * 4U;

        const lv_color_t *src = color_p + (y1 - area->y1) * act_w + (x1 - area->x1);
        uint8_t *dst = s_fb_mem + (size_t)y1 * s_line_len + (size_t)x1 * 4U;

        for (int32_t y = y1; y <= y2; y++) {
            memcpy(dst, src, row_bytes);
            src += act_w;
            dst += s_line_len;
        }
    }

    lv_disp_flush_ready(drv);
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

void rpi_fbdev_set_video_active(bool active)
{
    s_video_active = active;
}

bool rpi_fbdev_is_video_active(void)
{
    return s_video_active;
}
