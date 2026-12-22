#define _DEFAULT_SOURCE
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "lvgl/lvgl.h"
#include "gui_guider.h"
#include "custom.h"
#include "dashboard_theme.h"

#include "aa_stub.h"
#include "rpi_evdev.h"
#include "rpi_fbdev.h"
#include "rpi_tick.h"

lv_ui guider_ui;

static volatile sig_atomic_t s_running = 1;
static uint64_t s_start_ms = 0;

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

uint32_t rpi_tick_ms(void)
{
    if (s_start_ms == 0) {
        s_start_ms = mono_ms();
    }
    return (uint32_t)(mono_ms() - s_start_ms);
}

static void on_signal(int sig)
{
    (void)sig;
    s_running = 0;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    s_start_ms = mono_ms();

    fprintf(stderr, "vesc-display (RPi 3A+): starting...\n");

    lv_init();

    const char *fb_dev = getenv("FB_DEV");
    if (!rpi_fbdev_init(fb_dev ? fb_dev : "/dev/fb0")) {
        return 1;
    }
    if (!rpi_fbdev_register_lvgl()) {
        rpi_fbdev_deinit();
        return 2;
    }

    const char *touch_dev = getenv("TOUCH_DEV");
    rpi_evdev_init(touch_dev, aa_stub_toggle);
    rpi_evdev_register_lvgl();

    /* Initialize Super VESC Display UI */
    setup_ui(&guider_ui);
    custom_init(&guider_ui);
    aa_stub_init();

    fprintf(stderr, "vesc-display (RPi 3A+): UI initialized (%d themes)\n",
            dashboard_theme_count());

    while (s_running) {
        uint32_t wait_ms = lv_timer_handler();
        if (wait_ms > 16U) wait_ms = 16U;
        if (wait_ms < 2U)  wait_ms = 2U;
        usleep(wait_ms * 1000U);
    }

    fprintf(stderr, "vesc-display (RPi 3A+): shutting down\n");
    rpi_evdev_deinit();
    rpi_fbdev_deinit();
    return 0;
}
