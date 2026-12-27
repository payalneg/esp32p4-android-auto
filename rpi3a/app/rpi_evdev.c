#include "rpi_evdev.h"
#include "rpi_fbdev.h"
#include "rpi_tick.h"
#include "touch_input.h"

extern touch_mode_t rpi_touch_get_mode(void);
extern void rpi_touch_forward_to_aa(uint16_t x, uint16_t y, bool pressed);

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define MAX_MT_SLOTS 10

static int  s_fd = -1;
static char s_dev_path[300];
static bool s_auto_detect = true;
static uint32_t s_last_probe_ms = 0;

static int32_t s_x = 0;
static int32_t s_y = 0;
static bool    s_pressed = false;

static int32_t s_min_x = 0, s_max_x = 799;
static int32_t s_min_y = 0, s_max_y = 479;
static bool    s_has_abs_x = false, s_has_abs_y = false;

/* Multitouch tracking (Protocol B) */
static int  s_cur_slot = 0;
static bool s_slot_active[MAX_MT_SLOTS];
static int32_t s_slot_x[MAX_MT_SLOTS];
static int32_t s_slot_y[MAX_MT_SLOTS];
static bool s_using_mt = false;

/* 3-finger tap gesture for Android Auto / VESC dashboard toggle */
static rpi_three_finger_cb_t s_three_finger_cb = NULL;
static bool                  s_three_finger_fired = false;
static uint32_t              s_last_3f_ms = 0;

static lv_indev_drv_t s_indev_drv;

static bool find_touch_device(char *out, size_t out_sz)
{
    DIR *d = opendir("/sys/class/input");
    if (!d) return false;

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strncmp(ent->d_name, "event", 5) != 0) continue;

        char name_path[320];
        snprintf(name_path, sizeof(name_path), "/sys/class/input/%.64s/device/name", ent->d_name);
        FILE *f = fopen(name_path, "r");
        if (!f) continue;

        char name[128] = {0};
        if (fgets(name, sizeof(name), f)) {
            size_t len = strlen(name);
            while (len > 0 && (name[len - 1] == '\n' || name[len - 1] == '\r')) {
                name[--len] = '\0';
            }
            if (strcmp(name, "raspberrypi-ts") == 0 ||
                strstr(name, "FT5406") != NULL ||
                strstr(name, "ft5406") != NULL ||
                strstr(name, "touch") != NULL ||
                strstr(name, "Touch") != NULL) {
                snprintf(out, out_sz, "/dev/input/%.64s", ent->d_name);
                fclose(f);
                closedir(d);
                return true;
            }
        }
        fclose(f);
    }

    closedir(d);
    return false;
}

static bool open_evdev(const char *path)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }

    struct input_absinfo abs;
    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &abs) == 0 && abs.maximum > abs.minimum) {
        s_min_x = abs.minimum;
        s_max_x = abs.maximum;
        s_has_abs_x = true;
    } else if (ioctl(fd, EVIOCGABS(ABS_X), &abs) == 0 && abs.maximum > abs.minimum) {
        s_min_x = abs.minimum;
        s_max_x = abs.maximum;
        s_has_abs_x = true;
    }

    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &abs) == 0 && abs.maximum > abs.minimum) {
        s_min_y = abs.minimum;
        s_max_y = abs.maximum;
        s_has_abs_y = true;
    } else if (ioctl(fd, EVIOCGABS(ABS_Y), &abs) == 0 && abs.maximum > abs.minimum) {
        s_min_y = abs.minimum;
        s_max_y = abs.maximum;
        s_has_abs_y = true;
    }

    s_fd = fd;
    fprintf(stderr, "rpi_evdev: opened %s (x=%d..%d, y=%d..%d)\n",
            path, s_min_x, s_max_x, s_min_y, s_max_y);
    return true;
}

static int32_t scale_coord(int32_t v, int32_t min_v, int32_t max_v, int32_t target_max)
{
    if (max_v <= min_v) return v;
    if (v < min_v) v = min_v;
    if (v > max_v) v = max_v;
    return (int32_t)(((int64_t)(v - min_v) * target_max) / (max_v - min_v));
}

bool rpi_evdev_init(const char *dev_path, rpi_three_finger_cb_t three_finger_cb)
{
    s_three_finger_cb = three_finger_cb;
    memset(s_slot_active, 0, sizeof(s_slot_active));

    if (dev_path && *dev_path) {
        snprintf(s_dev_path, sizeof(s_dev_path), "%s", dev_path);
        s_auto_detect = false;
        if (open_evdev(s_dev_path)) {
            return true;
        }
        fprintf(stderr, "rpi_evdev: %s not ready yet, will retry\n", s_dev_path);
        return true;
    }

    s_auto_detect = true;
    if (find_touch_device(s_dev_path, sizeof(s_dev_path))) {
        open_evdev(s_dev_path);
    } else {
        fprintf(stderr, "rpi_evdev: no touch device found yet, will auto-probe\n");
    }
    return true;
}

void rpi_evdev_deinit(void)
{
    if (s_fd >= 0) {
        close(s_fd);
        s_fd = -1;
    }
}

static void evdev_read_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    (void)drv;

    if (s_fd < 0) {
        uint32_t now = rpi_tick_ms();
        if (now - s_last_probe_ms >= 1000U) {
            s_last_probe_ms = now;
            if (s_auto_detect) {
                if (find_touch_device(s_dev_path, sizeof(s_dev_path))) {
                    open_evdev(s_dev_path);
                }
            } else if (s_dev_path[0]) {
                open_evdev(s_dev_path);
            }
        }
        data->point.x = (lv_coord_t)s_x;
        data->point.y = (lv_coord_t)s_y;
        data->state   = LV_INDEV_STATE_RELEASED;
        return;
    }

    struct input_event ev;
    for (;;) {
        ssize_t n = read(s_fd, &ev, sizeof(ev));
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            fprintf(stderr, "rpi_evdev: read error (%s), closing\n", strerror(errno));
            close(s_fd);
            s_fd = -1;
            s_pressed = false;
            break;
        }
        if (n < (ssize_t)sizeof(ev)) break;

        if (ev.type == EV_ABS) {
            switch (ev.code) {
            case ABS_MT_SLOT:
                s_using_mt = true;
                if (ev.value >= 0 && ev.value < MAX_MT_SLOTS) {
                    s_cur_slot = ev.value;
                }
                break;
            case ABS_MT_TRACKING_ID:
                s_using_mt = true;
                if (s_cur_slot >= 0 && s_cur_slot < MAX_MT_SLOTS) {
                    s_slot_active[s_cur_slot] = (ev.value >= 0);
                }
                break;
            case ABS_MT_POSITION_X:
                s_using_mt = true;
                if (s_cur_slot >= 0 && s_cur_slot < MAX_MT_SLOTS) {
                    s_slot_x[s_cur_slot] = s_has_abs_x
                        ? scale_coord(ev.value, s_min_x, s_max_x, LV_HOR_RES_MAX - 1)
                        : ev.value;
                }
                break;
            case ABS_MT_POSITION_Y:
                s_using_mt = true;
                if (s_cur_slot >= 0 && s_cur_slot < MAX_MT_SLOTS) {
                    s_slot_y[s_cur_slot] = s_has_abs_y
                        ? scale_coord(ev.value, s_min_y, s_max_y, LV_VER_RES_MAX - 1)
                        : ev.value;
                }
                break;
            case ABS_X:
                if (!s_using_mt) {
                    s_x = s_has_abs_x
                        ? scale_coord(ev.value, s_min_x, s_max_x, LV_HOR_RES_MAX - 1)
                        : ev.value;
                }
                break;
            case ABS_Y:
                if (!s_using_mt) {
                    s_y = s_has_abs_y
                        ? scale_coord(ev.value, s_min_y, s_max_y, LV_VER_RES_MAX - 1)
                        : ev.value;
                }
                break;
            default:
                break;
            }
        } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
            if (!s_using_mt) {
                s_pressed = (ev.value != 0);
            }
        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
            if (s_using_mt) {
                int active_count = 0;
                int primary = -1;
                for (int i = 0; i < MAX_MT_SLOTS; i++) {
                    if (s_slot_active[i]) {
                        active_count++;
                        if (primary < 0) primary = i;
                    }
                }
                if (active_count >= 3) {
                    bool was_pressed = s_pressed;
                    s_pressed = false;
                    uint32_t now = rpi_tick_ms();
                    if (!s_three_finger_fired && (now - s_last_3f_ms >= 450U)) {
                        s_three_finger_fired = true;
                        s_last_3f_ms = now;
                        if (was_pressed && rpi_touch_get_mode() == TOUCH_MODE_AA) {
                            /* Release any initial single-finger press before leaving AA */
                            rpi_touch_forward_to_aa((uint16_t)s_x, (uint16_t)s_y, false);
                        }
                        if (s_three_finger_cb) {
                            s_three_finger_cb();
                        }
                    }
                } else if (active_count == 0) {
                    s_three_finger_fired = false;
                    s_pressed = false;
                } else if (s_three_finger_fired) {
                    /* Swallow remaining finger lift after 3-finger tap. */
                    s_pressed = false;
                } else if (primary >= 0) {
                    s_x = s_slot_x[primary];
                    s_y = s_slot_y[primary];
                    s_pressed = true;
                }
            }
        }
    }

    int32_t out_x = s_x;
    int32_t out_y = s_y;
    if (rpi_fbdev_get_flip()) {
        out_x = (LV_HOR_RES_MAX - 1) - out_x;
        out_y = (LV_VER_RES_MAX - 1) - out_y;
    }

    if (rpi_touch_get_mode() == TOUCH_MODE_AA) {
        rpi_touch_forward_to_aa((uint16_t)out_x, (uint16_t)out_y, s_pressed);
        data->point.x = (lv_coord_t)out_x;
        data->point.y = (lv_coord_t)out_y;
        data->state   = LV_INDEV_STATE_RELEASED;
        return;
    }

    /* Left-edge swipe detector (opens the LISP quick-action drawer, matching ESP32-P4) */
    extern void rpi_touch_fire_edge_swipe(void);
    static bool    edge_prev_pressed = false;
    static bool    edge_candidate    = false;
    static bool    edge_fired        = false;
    static int32_t edge_start_x      = 0;

    if (s_pressed && !edge_prev_pressed) {
        edge_candidate = (out_x < 60);
        edge_fired     = false;
        edge_start_x   = out_x;
    } else if (s_pressed && edge_candidate && !edge_fired &&
               (out_x - edge_start_x) >= 80) {
        edge_fired = true;
        rpi_touch_fire_edge_swipe();
    } else if (!s_pressed) {
        edge_candidate = false;
        edge_fired     = false;
    }
    edge_prev_pressed = s_pressed;

    data->point.x = (lv_coord_t)out_x;
    data->point.y = (lv_coord_t)out_y;
    data->state   = (s_pressed && !edge_fired) ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

lv_indev_t *rpi_evdev_register_lvgl(void)
{
    lv_indev_drv_init(&s_indev_drv);
    s_indev_drv.type    = LV_INDEV_TYPE_POINTER;
    s_indev_drv.read_cb = evdev_read_cb;
    return lv_indev_drv_register(&s_indev_drv);
}
