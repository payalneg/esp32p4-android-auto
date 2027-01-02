#define _DEFAULT_SOURCE
#include <poll.h>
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
#include "ble_nav.h"
#include "music_info_view.h"
#include "nav_screen.h"
#include "nav_tiles.h"
#include "notif_toast.h"
#include "rpi_aa_bt.h"
#include "rpi_aa_server.h"
#include "rpi_carplay.h"
#include "rpi_ble_central.h"
#include "rpi_ble_gatt.h"
#include "rpi_evdev.h"
#include "rpi_fbdev.h"
#include "rpi_http.h"
#include "rpi_ota.h"
#include "rpi_settings.h"
#include "rpi_tick.h"
#include "rpi_vesc.h"
#include "settings_wrapper.h"
#include "touch_input.h"
extern touch_mode_t rpi_touch_get_mode(void);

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

/* Attach/detach the original ESP32-P4 music_info_view (album art + controls)
 * whenever the active dashboard theme screen changes. */
static void on_dashboard_theme_switched(lv_obj_t *new_screen, lv_obj_t *music_tile)
{
    (void)new_screen;
    music_info_view_detach();
    if (music_tile && settings_wrapper_get_music_widget_enabled()) {
        music_info_view_set_buttons_visible(settings_wrapper_get_music_buttons_enabled());
        music_info_view_attach(music_tile);
    }
}

#ifdef TF811_PORT
/* Until a VESC transport is enabled, show the normal disconnected warning.
 * Do not fabricate telemetry or interfere with the user-selected demo. */
static void tf811_disconnected_tick(lv_timer_t *timer)
{
    (void)timer;
    if (!dashboard_demo_is_active()) update_esc_connection_status(false);
}
#endif

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    s_start_ms = mono_ms();

    fprintf(stderr, "vesc-display (%s): starting...\n", rpi_get_board_model());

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

    /* Load persisted settings before UI init so saved theme & units apply immediately */
    rpi_settings_load();

    /* Initialize Super VESC Display UI */
    setup_ui(&guider_ui);
    custom_init(&guider_ui);
    touch_input_set_edge_swipe_cb(lisp_panel_open_async);
    dashboard_theme_set_switch_cb(on_dashboard_theme_switched);
    dashboard_theme_reapply_chrome();
    aa_stub_init();
    nav_tiles_init();
    nav_screen_init();
    ble_nav_init();
    notif_toast_init();

    /* Switch to persisted dashboard theme if non-default */
    uint8_t saved_theme = settings_wrapper_get_dashboard_theme();
    if (saved_theme > 0 && saved_theme < (uint8_t)dashboard_theme_count()) {
        dashboard_theme_set(saved_theme);
    }

#if defined(TF811_PORT) && !defined(RPI_HAVE_DBUS)
    tf811_disconnected_tick(NULL);
    lv_timer_create(tf811_disconnected_tick, 250, NULL);
#endif

    /* Start persistent settings autosave, VESC USB/SocketCAN telemetry, AA TCP :5288, BT RFCOMM & BLE GATT */
    rpi_settings_start_autosave();
#if defined(TF811_PORT) && defined(RPI_HAVE_DBUS)
    rpi_vesc_start(); /* UI timer and BLE telemetry; no wired CAN/USB yet */
#if defined(PAL_LINUX_AA_ENABLED)
    rpi_aa_server_start();
    rpi_aa_bt_start();
    rpi_carplay_start();
#endif
    rpi_ble_gatt_start();
    rpi_ble_central_start();
#endif
    #ifndef TF811_PORT
    rpi_vesc_start();
    rpi_aa_server_start();
    rpi_aa_bt_start();
    rpi_carplay_start();
    rpi_ble_gatt_start();
    rpi_ble_central_start();
    rpi_http_start();
    extern void pas_init(void);
    extern void speed_sensor_init(void);
    extern void odo_persist_init(void);
    odo_persist_init();
    pas_init();
    speed_sensor_init();
    #endif

    fprintf(stderr, "vesc-display (%s): UI initialized (%d themes, active=%u)\n",
            rpi_get_board_model(), dashboard_theme_count(), saved_theme);

    bool boot_confirmed = false;
    while (s_running && !rpi_ota_restart_requested()) {
        if (!boot_confirmed && rpi_tick_ms() >= 5000U) {
            #ifndef TF811_PORT
            rpi_ota_confirm_boot();
            #endif
            boot_confirmed = true;
        }
        uint32_t wait_ms = lv_timer_handler();
        if (wait_ms > 16U) wait_ms = 16U;
        if (wait_ms < 2U)  wait_ms = 2U;
        extern void rpi_lvgl_async_drain(void);
        rpi_lvgl_async_drain();
        int efd = rpi_evdev_get_fd();
        if (efd >= 0 && rpi_touch_get_mode() == TOUCH_MODE_AA) {
            struct pollfd pfd = { .fd = efd, .events = POLLIN };
            if (poll(&pfd, 1, (int)wait_ms) > 0 && (pfd.revents & (POLLIN | POLLERR | POLLHUP))) {
                rpi_evdev_poll_aa();
            }
        } else {
            usleep(wait_ms * 1000U);
        }
    }

    int exit_code = rpi_ota_restart_requested() ? RPI_OTA_EXIT_RESTART : 0;
    fprintf(stderr, "vesc-display (%s): shutting down (rc=%d)\n", rpi_get_board_model(), exit_code);
    #ifndef TF811_PORT
    rpi_http_stop();
    rpi_ble_central_stop();
    rpi_ble_gatt_stop();
    rpi_carplay_stop();
    rpi_aa_bt_stop();
    rpi_aa_server_stop();
    rpi_vesc_stop();
    rpi_settings_save_now();
    #endif
#if defined(TF811_PORT) && defined(RPI_HAVE_DBUS)
    rpi_ble_central_stop();
    rpi_ble_gatt_stop();
#if defined(PAL_LINUX_AA_ENABLED)
    rpi_carplay_stop();
    rpi_aa_bt_stop();
    rpi_aa_server_stop();
#endif
    rpi_vesc_stop();
    rpi_settings_save_now();
#endif
    rpi_evdev_deinit();
    rpi_fbdev_deinit();
    return exit_code;
}
