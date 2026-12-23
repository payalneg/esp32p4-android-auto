#include "boot_guard.h"
#include "crash_report.h"
#include <stdio.h>
#include <stdlib.h>

#include "bsp/esp-bsp.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_lv_adapter_input.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs_flash.h"

/* Constructor that runs LATE in do_global_ctors() (priority 65535 = lowest
 * among priority-tagged, but still before untagged constructors).
 * Prints free MALLOC_CAP_INTERNAL+8BIT heap to bracket who consumed it. */
__attribute__((constructor(65535)))
static void heap_probe_post_priority_ctors(void)
{
    size_t internal8 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    esp_rom_printf("HEAP_PROBE A (post-priority-ctors) free=%u largest=%u\n",
                   (unsigned)internal8, (unsigned)largest);
}

/* port_start_app_hook is a weak symbol declared in
 * components/freertos/app_startup.c, called from esp_startup_start_app()
 * AFTER xTaskCreatePinnedToCore(main_task) but BEFORE vTaskStartScheduler.
 * That's the last point where we can measure heap before IDLE allocs. */
void port_start_app_hook(void)
{
    size_t internal8 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    esp_rom_printf("HEAP_PROBE B (pre-scheduler) free=%u largest=%u\n",
                   (unsigned)internal8, (unsigned)largest);
}

#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32P4
#include "aa_overclock.h"
#include "vbat_routing.h"
#endif
#if CONFIG_AA_ENABLE
#include "aa_link_status.h"
#include "bt_agent_ota.h"
#include "bt_link.h"
#include "c6_ota.h"
#include "display_video.h"
#include "h264_pipe.h"
#include "idle_screen.h"
#include "tcp_server.h"
#endif
#if CONFIG_NAV_ENABLE
#include "nav_screen.h"
#endif
#include "ble_host.h"
#include "ble_nus.h"
#include "notif_bridge.h"
#include "notif_toast.h"
#include "fw_prompt.h"
#include "pas.h"
#include "speed_sensor.h"
#include "bms_battery.h"
#include "music_info_view.h"
#include "gui_guider.h"
#include "dashboard_theme.h"
#include "board.h"
#include "config.h"
#include "dev_settings.h"
#include "display_init.h"
#include "splash_screen.h"
#include "charge_prompt.h"
#include "log_capture.h"
#include "mdns_advertise.h"
#include "ota_http.h"
#include "files_http.h"
#include "lisp_http.h"
#include "ota_screen.h"
#include "touch_input.h"
#include "ui_mode.h"
#include "debug_uart_bridge.h"
#include "debug_wifi.h"
#include "vesc_can/comm_can.h"
#include "vesc_can/vesc_link.h"
#include "vesc_ble_link.h"
#include "vesc_usb_link.h"
#include "vesc_head2.h"
#include "vesc_battery_calc.h"
#include "vesc_can/vesc_lisp_poll.h"
#include "vesc_can/vesc_lisp_console.h"
#include "vesc_can/vesc_rt_data.h"
#include "vesc_can/vesc_io_data.h"
#include "vesc_can/vesc_lisp_code.h"
#include "vesc_can/vesc_lisp_panel.h"
#include "vesc_config/vesc_config.h"
#include "vesc_config/vesc_config_transport.h"
#include "vesc_sim.h"
#include "vesc_trip_persist.h"
#include "vesc_odo_persist.h"
#include "trip_log.h"
#include "vesc_ui_updater.h"
#include "wifi_manager.h"

static const char *TAG = "main";

/* Force ld to pull main/files_screen.c.o out of libmain.a so its strong
 * files_screen_show() overrides the weak printf stub in
 * components/vesc_ui/custom.c (kept so vesc_ui links standalone and the
 * desktop simulator still builds). libvesc_ui.a comes earlier on the link
 * line, so its weak definition would otherwise satisfy custom.c's call and
 * files_screen.c.o would never be pulled in. files_screen.c exports a unique
 * non-weak anchor symbol; referencing it by address here makes ld follow the
 * strong undefined ref into libmain.a, dragging the strong files_screen_show
 * along to win the weak-vs-strong tie-break. */
extern const int files_screen_link_anchor;
__attribute__((used))
static const int *const force_link_main_strongs[] = {
    &files_screen_link_anchor,
};

/* Defined in Super_VESC_Display/custom/lisp_panel.c (vesc_ui component). Opens
 * the LISP quick-action panel; safe to call from any task — it marshals onto
 * the LVGL thread and no-ops unless the dashboard is the live screen. Declared
 * here to avoid pulling the heavy gui_guider/custom.h into the firmware side. */
extern void lisp_panel_open_async(void);

/* ---- Custom LVGL touch indev fed by touch_input.c ----
 *
 * BSP auto-installs its own LVGL touch indev that reads GT911 directly. We
 * unregister it and create our own pointer-typed indev that pulls from
 * touch_input's shared state, so:
 *   - touch_input is the single GT911 reader (no I2C race),
 *   - in TOUCH_MODE_AA the indev sees pressed=false (LVGL stops getting
 *     events even though polling continues),
 *   - in TOUCH_MODE_LVGL touches flow into the dashboard normally.
 *
 * LVGL 8.3 indev API: lv_indev_drv_init + lv_indev_drv_register
 * (lv_indev_create / lv_indev_set_* arrived in LVGL 9). */
static lv_indev_drv_t s_lvgl_touch_drv;

static void lvgl_touch_read_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    (void)drv;
    bool pressed = false;
    uint16_t x = 0, y = 0;
    touch_input_lvgl_read(&x, &y, &pressed);
    data->state   = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    data->point.x = x;
    data->point.y = y;
}

static void install_lvgl_touch_indev(void)
{
    /* Drop BSP's auto-installed touch indev (it would race our reader on
     * the same GT911 over I2C). */
    lv_indev_t *bsp_indev = bsp_display_get_input_dev();
    if (bsp_indev) {
        if (esp_lv_adapter_unregister_touch(bsp_indev) == ESP_OK) {
            ESP_LOGI(TAG, "BSP touch indev unregistered");
        } else {
            ESP_LOGW(TAG, "BSP touch indev unregister failed");
        }
    }

    /* lv_indev_drv_register touches LVGL globals — hold the BSP lock. */
    if (bsp_display_lock(1000) != ESP_OK) {
        ESP_LOGW(TAG, "lvgl indev: bsp_display_lock failed — skipping");
        return;
    }
    lv_indev_drv_init(&s_lvgl_touch_drv);
    s_lvgl_touch_drv.type    = LV_INDEV_TYPE_POINTER;
    s_lvgl_touch_drv.read_cb = lvgl_touch_read_cb;
    lv_indev_t *indev = lv_indev_drv_register(&s_lvgl_touch_drv);
    bsp_display_unlock();
    if (indev) {
        ESP_LOGI(TAG, "custom LVGL touch indev registered");
    } else {
        ESP_LOGW(TAG, "custom LVGL touch indev registration failed");
    }
}

/* Re-assembled VESC packets land here: the RT-data parser, the LISP / IO /
 * config / panel handlers, and the BLE NUS bridge so VESC Tool over BLE sees
 * the answers to its own requests. Every handler gates on its own state (the
 * leading COMM_PACKET_ID byte, connection state, an in-flight operation), so
 * the fan-out itself is unconditional. The bridge is the exception: it must
 * also know who asked — ble_nus_forward_response() drops the replies to the
 * dashboard's own polls, which VESC Tool would otherwise decode as its own
 * data (speed and Ah collapsing to zero once a second on a BLE link). */
static void vesc_packet_dispatch(const uint8_t *data, unsigned int len)
{
    vesc_rt_data_process_response(data, len);
    /* COMM_LISP_GET_STATS replies. Unconditional: the periodic poll is off by
     * default, but the web editor asks for stats one request at a time and
     * still needs the answer parsed. Gates on data[0] like everything here. */
    vesc_lisp_poll_process_response(data, len);
    /* Script output — COMM_LISP_PRINT / COMM_PRINT — into the console ring
     * the web editor polls. Unsolicited, arrives whenever a script prints. */
    vesc_lisp_console_process_response(data, len);
    /* ADC/PPM decoded inputs for the realtime viewer (gated active). */
    vesc_io_data_process_response(data, len);
    /* LISP code upload/read acks (gated on an in-flight operation). */
    vesc_lisp_code_process_response(data, len);
    /* Config GET/SET/FW_VERSION replies (COMM ids 0, 13-18). Gates on data[0]
     * and ignores packets it doesn't own. */
    vesc_config_transport_process_response(data, len);
    /* LISP quick-action panel UI_DESC/STATE replies (COMM_CUSTOM_APP_DATA +
     * 'VP' magic). Gates internally; ignores everything else. */
    vesc_lisp_panel_process_response(data, len);
    /* Second-head temperatures, polled instead of broadcast on a BLE link.
     * Gates on COMM_GET_VALUES_SELECTIVE, which nothing else here sends. */
    vesc_head2_process_response(data, len);
    ble_nus_forward_response(data, (uint16_t)len);
}

static void init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

/* settings_set_can_speed → here. Re-arms the TWAI driver with the new
 * baud rate, keeping the current controller_id from settings. */
static void on_can_speed_changed(int new_kbps)
{
    /* Nothing to re-arm while the VESC link is BLE — and installing TWAI
     * behind the live transport's back is exactly the surprise to avoid. */
    if (vesc_link_get_mode() != VESC_LINK_MODE_CAN) return;
    if (comm_can_reinit(settings_get_controller_id(), new_kbps) != ESP_OK) {
        ESP_LOGW(TAG, "comm_can_reinit(%d kbps) failed", new_kbps);
    }
}

/* settings_set_screen_brightness → here. bsp_display_brightness_set is
 * a thin LEDC duty wrapper, safe to call from the UI task. */
static void on_brightness_changed(uint8_t pct)
{
    bsp_display_brightness_set(pct);
}

/* dashboard_theme switch hook → re-home the phone-side music tile onto the
 * active theme's widget (or tear it down when the theme has none). Fires on the
 * first build and on every live theme switch, always on the LVGL thread with
 * the BSP lock already held by the caller. */
static void on_dashboard_theme_switched(lv_obj_t *screen, lv_obj_t *music_tile)
{
    (void)screen;
    music_info_view_destroy();
    if (!music_tile) return;
    if (settings_get_music_widget_enabled()) {
        lv_obj_clear_flag(music_tile, LV_OBJ_FLAG_HIDDEN);
        music_info_view_set_buttons_visible(settings_get_music_buttons_enabled());
        music_info_view_attach(music_tile);
    } else {
        /* Off: leave the theme's reserved tile empty and out of hit-testing. */
        lv_obj_add_flag(music_tile, LV_OBJ_FLAG_HIDDEN);
    }
}

/* Settings → Display → "Music buttons": hide/show prev/play/next without
 * rebuilding the card (album art stays). */
static void on_music_buttons_changed(bool on)
{
    music_info_view_set_buttons_visible(on);
}

/* settings_set_controller_id → here. Reinit TWAI so STATUS_* frames go
 * out under the new ID. Speed comes back from settings (single source). */
static void on_controller_id_changed(uint8_t new_id)
{
    if (vesc_link_get_mode() != VESC_LINK_MODE_CAN) return;
    if (comm_can_reinit(new_id, (int)settings_get_can_speed()) != ESP_OK) {
        ESP_LOGW(TAG, "comm_can_reinit(ctrl=%u) failed", new_id);
    }
}

/* Identity for VESC Tool's CAN scan: it pings the bus, then asks each node
 * that answered for its firmware version, and lists whoever stays quiet as
 * "Unknown". UUID = our WiFi MAC so two units on one bus are still
 * distinguishable. CAN mode only — over BLE we are not a node on the bus at
 * all and simply do not appear in that scan. */
static void announce_can_identity(void)
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    const esp_app_desc_t *desc = esp_app_get_description();
    unsigned maj = 0, min = 0;
    if (desc) sscanf(desc->version, "%u.%u", &maj, &min);
    comm_can_set_fw_info("Super VESC Display", (uint8_t)maj, (uint8_t)min,
                         mac, sizeof(mac));
}

/* Bring up whichever transport the user picked. Returns false only when the
 * CAN driver refuses to install — a BLE link that is merely not connected yet
 * is still a working configuration (the pollers wait for it), so BLE mode
 * always succeeds here. */
static bool vesc_link_bringup(uint8_t ctrl_id, int can_kbps)
{
    const vesc_link_kind_t kind = settings_get_vesc_link_kind();
    if (kind == VESC_LINK_KIND_BLE) {
        vesc_link_set_mode(VESC_LINK_MODE_BLE);
        vesc_ble_link_start();
        return true;
    }
    if (kind == VESC_LINK_KIND_USB) {
        vesc_link_set_mode(VESC_LINK_MODE_USB);
        vesc_usb_link_start();
        return true;
    }
    if (comm_can_start(CONFIG_VESC_CAN_TX_GPIO, CONFIG_VESC_CAN_RX_GPIO,
                       ctrl_id, can_kbps) != ESP_OK) {
        return false;
    }
    announce_can_identity();
    return true;
}

/* The actual transport swap. Runs on a timer task, never on the caller's:
 * the setter fires from the LVGL thread, and tearing a transport down means
 * stopping pollers and installing/removing a driver. */
static void vesc_link_swap_cb(void *arg)
{
    const vesc_link_kind_t kind = (vesc_link_kind_t)(intptr_t)arg;

    vesc_rt_data_stop();
    vesc_lisp_panel_polls_pause(true);
    vesc_io_data_set_active(false);

    if (kind == VESC_LINK_KIND_BLE) {
        vesc_link_set_mode(VESC_LINK_MODE_BLE);
        comm_can_stop();
        vesc_usb_link_stop();
        vesc_ble_link_start();
    } else if (kind == VESC_LINK_KIND_USB) {
        vesc_ble_link_stop();
        vesc_link_set_mode(VESC_LINK_MODE_USB);
        comm_can_stop();
        vesc_usb_link_start();
    } else {
        vesc_ble_link_stop();
        vesc_usb_link_stop();
        vesc_link_set_mode(VESC_LINK_MODE_CAN);
        if (comm_can_start(CONFIG_VESC_CAN_TX_GPIO, CONFIG_VESC_CAN_RX_GPIO,
                           settings_get_controller_id(),
                           (int)settings_get_can_speed()) == ESP_OK) {
            announce_can_identity();
        } else {
            ESP_LOGW(TAG, "CAN restart failed — dashboard will show no data");
        }
    }

    vesc_lisp_panel_polls_pause(false);
    vesc_rt_data_start();
    ESP_LOGW(TAG, "VESC link switched to %s",
             kind == VESC_LINK_KIND_BLE ? "BLE" :
             kind == VESC_LINK_KIND_USB ? "USB" : "CAN");
}

/* settings_set_vesc_link_kind → here, on the LVGL thread. Hand the work to a
 * zero-delay one-shot timer (same trick ble_nus.c uses for its poller-resume)
 * so the UI thread never blocks on a driver teardown. */
static void on_vesc_link_changed(vesc_link_kind_t kind)
{
    static esp_timer_handle_t s_swap_timer;
    if (s_swap_timer) esp_timer_delete(s_swap_timer);
    const esp_timer_create_args_t args = {
        .callback = vesc_link_swap_cb,
        .arg      = (void *)(intptr_t)kind,
        .name     = "vesc_link_swap",
    };
    if (esp_timer_create(&args, &s_swap_timer) != ESP_OK) return;
    esp_timer_start_once(s_swap_timer, 0);
}

/* settings_set_target_vesc_id → here. Both pollers store the target ID
 * statically; vesc_*_init is documented as safe to call repeatedly so
 * we just re-init them and the next poll cycle hits the new node. */
static void on_target_id_changed(uint8_t new_id)
{
    /* *_init() resets the pollers to inactive, so restore the running state
     * after re-pointing them — otherwise picking a new target (e.g. one found
     * by the CAN scan) leaves the dashboard polling nothing until reboot. */
    bool io_was_active = vesc_io_data_is_active();
    vesc_rt_data_init(new_id, CONFIG_VESC_CAN_RT_INTERVAL_MS);
    vesc_rt_data_start();
    vesc_lisp_poll_init(new_id, CONFIG_VESC_CAN_LISP_INTERVAL_MS);
#if CONFIG_VESC_CAN_LISP_POLL_ENABLE
    vesc_lisp_poll_start();
#endif
    vesc_io_data_init(new_id, 150);
    if (io_was_active) vesc_io_data_set_active(true);
    vesc_lisp_code_set_target(new_id);
    vesc_lisp_panel_set_target(new_id);
    ESP_LOGI(TAG, "VESC target ID -> %u (fresh poll scheduled)", new_id);
}

#if CONFIG_AA_ENABLE
/* settings_set_aa_autoconnect → here. Forwards to the BT agent so it can
 * arm or disarm its auto-reconnect-on-boot loop without a P4 restart. The
 * agent persists the value to its own NVS, so this call is also fine if
 * bt_link_init hasn't completed yet — the UART write is a no-op when the
 * driver isn't installed, and the value re-syncs from the explicit send
 * we issue at boot below. */
static void on_aa_autoconnect_changed(bool on)
{
    bt_link_set_auto_reconnect(on);
}
#endif /* CONFIG_AA_ENABLE */

void app_main(void)
{
    /* Install the PSRAM-backed log ring buffer before anything else
     * logs, so the Logs screen in Settings can show the full boot
     * sequence (PMU register dumps, NVS contents, BLE init, …). */
    boot_guard_start();
    log_capture_init();

#if CONFIG_AA_ENABLE
    ESP_LOGI(TAG, "%s boot (Android Auto, aa_submode=%d)",
             BOARD_MODEL_NAME, CONNECTION_MODE);
#else
    ESP_LOGI(TAG, "%s boot (VESC dashboard)", BOARD_MODEL_NAME);
#endif

    /* Why did we (re)start? A mid-ride restart is invisible on the dashboard
     * but resets every in-RAM total, so the Logs screen has to be able to
     * answer it after the fact: POWERON is the normal case, TASK_WDT / INT_WDT
     * / PANIC point at a firmware hang, BROWNOUT at the supply. Logged at WARN
     * for anything other than a clean power-on so it stands out in the ring. */
    {
        esp_reset_reason_t rr = esp_reset_reason();
        const char *name;
        switch (rr) {
        case ESP_RST_POWERON:  name = "POWERON";  break;
        case ESP_RST_SW:       name = "SW";       break;
        case ESP_RST_PANIC:    name = "PANIC";    break;
        case ESP_RST_INT_WDT:  name = "INT_WDT";  break;
        case ESP_RST_TASK_WDT: name = "TASK_WDT"; break;
        case ESP_RST_WDT:      name = "WDT";      break;
        case ESP_RST_CPU_LOCKUP:name = "CPU_LOCKUP"; break;
        case ESP_RST_BROWNOUT: name = "BROWNOUT"; break;
        case ESP_RST_EXT:      name = "EXT";      break;
        case ESP_RST_DEEPSLEEP:name = "DEEPSLEEP";break;
        default:               name = "OTHER";    break;
        }
        if (rr == ESP_RST_POWERON || rr == ESP_RST_SW) {
            ESP_LOGI(TAG, "reset reason: %s (%d)", name, (int)rr);
        } else {
            ESP_LOGW(TAG, "reset reason: %s (%d) — previous run did not exit cleanly",
                     name, (int)rr);
        }
    }

    /* Publish our own (P4) firmware version to dev_settings so the Settings
     * screen can render it. BT + C6 entries get filled in further below as
     * those subsystems come up. */
    {
        const esp_app_desc_t *desc = esp_app_get_description();
        if (desc) fw_info_set_p4(desc->version);
    }
    ESP_LOGI(TAG, "HEAP_PROBE: app_main INTERNAL+8BIT free=%u largest=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

#if ENABLE_WALL_CLOCK
    /* Arm the PMU so the LP domain runs in AUTO mode (falls through to
     * VBAT/CR2032 when main power collapses). Required for the wall-
     * clock on the dashboard to survive USB-unplug — without this poke,
     * a POR wipes the LP_TIMER and the boot_time epoch in LP_STORE2/3.
     * Has to run before anything else that touches PMU state. */
    vbat_routing_enable();
#endif

    init_nvs();
    boot_guard_load();
    /* Persist any crash report / coredump from the previous boot to LittleFS
     * while the panel is still dark (avoids DSI flash-erase stalls) and before
     * recovery mode returns early so reports remain downloadable over BLE. */
    crash_report_boot_check();
    if (boot_guard_recovery()) {
        boot_guard_stage("recovery Bluetooth");
        ble_nus_init();
        ESP_ERROR_CHECK(ble_host_init());
        boot_guard_ready();
        ESP_LOGW(TAG, "Recovery: connect from phone; display and motor services skipped");
        return;
    }
    /* Settings cache is now ready for both the UI (settings_ui_init pulls
     * via settings_wrapper_init → settings_init) and our callback wiring
     * below. settings_init is idempotent. */
    settings_init();

    /* Smart battery calc needs NVS open before its first percentage call.
     * settings_init's nvs_flash_init has already run; battery_calc keeps its
     * own namespace ("battery_calc") for the remaining-Ah counter. */
    battery_calc_init();
    /* trip_persist tracks trip / Ah / uptime across VESC reboots — same NVS
     * pattern as battery_calc, separate namespace. The dashboard reset icon
     * eventually flows here via battery_calc_reset_trip_and_ah(). */
    trip_persist_init();
    /* Lifetime odometer mirror (base + trip), checkpointed by the trip log
     * below. Must be before trip_log_init(): the boot scan seeds it, and the
     * trip-reset hook it registers has to see any reset the battery tracker
     * fires on the first ESC reading. */
    odo_persist_init();
    /* Per-trip history on the raw "triplog" partition. MUST stay before
     * display_init(): it erases the dirty part of its sector runway
     * synchronously here, while the panel is still dark — every flash erase
     * freezes the screen otherwise. */
    trip_log_init();

#if CONFIG_IDF_TARGET_ESP32P4
    /* Bump CPU to 400 MHz before any peripheral / WiFi init so APB ratio
     * stays consistent. No-op unless CONFIG_AA_OVERCLOCK_400 is set. */
    if (!boot_guard_safe_display()) aa_overclock_400mhz_apply();
#endif

    boot_guard_stage("display");
    if (display_init() != ESP_OK) {
        ESP_LOGE(TAG, "display init failed; rebooting for recovery detection");
        abort();
    }
    /* display_init lights the backlight at 100% — apply the saved brightness
     * once the panel is up so user preference takes hold before any UI
     * draws. Brightness callback persists future changes from the slider. */
    bsp_display_brightness_set(settings_get_screen_brightness());
    settings_register_brightness_cb(on_brightness_changed);
    settings_register_music_buttons_cb(on_music_buttons_changed);

    /* Boot splash GIF (if /vescfs/splash.gif exists). Top-layer overlay that
     * covers the ~5 s dashboard build below; hidden once the dashboard is up
     * (splash_screen_hide after ui_mode_init), with a safety auto-hide. */
    splash_screen_show();

    /* idle first, ota second so the OTA overlay sits on top in z-order
     * (children of lv_scr_act() are stacked in creation order). The idle
     * screen is the AA one ("waiting for phone" + Connect); the dashboard-only
     * board never shows it. */
#if CONFIG_AA_ENABLE
    idle_screen_init();
#endif
    ota_screen_init();

    /* Replace BSP's auto-installed LVGL touch indev with our own that reads
     * from touch_input's shared state. Single GT911 reader for both AA and
     * VESC modes — must run before ui_mode_init so the dashboard sees touch
     * from frame 1. */
    install_lvgl_touch_indev();

    /* Register the music-tile re-home hook BEFORE the dashboard is built, so
     * the very first theme build (inside ui_mode_init) attaches the music tile
     * via the same path a live theme switch uses. */
    dashboard_theme_set_switch_cb(on_dashboard_theme_switched);

    /* Build the VESC dashboard offscreen and arm the 3-finger gesture
     * (works in both AA and VESC modes, even before phone connects).
     *
     * super_vesc_ui_init() walks ~1700 lines of GUI Guider widget creation
     * (~750 lv_obj_set_style_* calls) under the BSP lock on prio-1 main task
     * → IDLE0 starves for ~5 s and CONFIG_ESP_TASK_WDT_TIMEOUT_S=5 fires.
     * Detach IDLE0 from TWDT just for this one-shot init. */
    TaskHandle_t idle0 = xTaskGetIdleTaskHandleForCore(0);
    bool wdt_paused = (idle0 && esp_task_wdt_delete(idle0) == ESP_OK);
    esp_err_t ui_err = ui_mode_init();
    if (wdt_paused) {
        esp_task_wdt_add(idle0);
    }

    /* Dashboard (or idle, on failure) is now the live screen underneath —
     * drop the boot splash overlay. No-op if no splash was shown. */
    splash_screen_hide();

#if CONFIG_NAV_ENABLE
    /* Navigator screen — composes its map from the tiles, position and route
     * the companion app pushes over BLE (ble_nav.c). Built here rather than on
     * first use: its buffers should be claimed while PSRAM is still
     * unfragmented. Independent of the AA stack — it needs only BLE and the
     * panel, so the dashboard-only board gets it too; ui_mode falls back to
     * whatever else that board can show if this fails. */
    if (nav_screen_init() != ESP_OK) {
        ESP_LOGW(TAG, "navigator screen unavailable — the gesture has nothing to show");
    }
#endif
    /* "Battery charged — reset trip?" prompt: arm battery_calc's callback
     * now that LVGL is up, before the CAN poller can deliver the first ESC
     * reading (the check runs once per boot on that reading). */
    charge_prompt_init();
    if (ui_err == ESP_OK) {
#if CONFIG_AA_ENABLE || CONFIG_NAV_ENABLE
        /* 3-finger gesture toggles between the VESC dashboard and whichever
         * phone screen this board has — AA projection, the navigator, or on
         * the dashboard-only board just the navigator. The GT911 polling task
         * starts unconditionally so LVGL touch keeps working regardless. */
        touch_input_set_gesture_cb(ui_mode_toggle);
#endif
        /* Left-edge swipe opens the LISP quick-action panel. The handler
         * marshals to the LVGL task and no-ops unless the dashboard is the
         * live screen, so registering it unconditionally is safe. */
        touch_input_set_edge_swipe_cb(lisp_panel_open_async);
        touch_input_start(NULL, NULL);

        /* The phone-side music tile is now attached by the dashboard-theme
         * switch hook (on_dashboard_theme_switched), fired during the first
         * theme build inside ui_mode_init — no manual attach needed here, and
         * it re-homes correctly across live theme switches. */
    }

    /* Debug bridge over UART0 console: host-driven screenshot + touch
     * injection for UI test automation. No-op stub unless built with
     * CONFIG_DEBUG_UART_BRIDGE. Needs the display + indev up (done above). */
    boot_guard_stage("services");
#if CONFIG_DEBUG_UART_BRIDGE
    debug_uart_bridge_init();
#endif

    /* VESC CAN bring-up. Independent from the AA pipeline — runs the
     * second the dashboard is alive so RT data starts streaming even
     * before WiFi is up. The decode-side handler routes reassembled
     * VESC packets to vesc_rt_data (and vesc_lisp_poll if enabled). */
    /* The BLE transport's own plumbing (parser, request queue, paired-adapter
     * address) comes up before the link is chosen, so bring-up below can just
     * ask it to connect. It touches no NimBLE state that must wait for
     * ble_host_init: binding an address only records the wish, and the actual
     * connect is armed from the stack's sync callback. */
    vesc_ble_link_init();
    vesc_usb_link_init();

    int     can_kbps = (int)settings_get_can_speed();
    uint8_t ctrl_id  = settings_get_controller_id();
    uint8_t tgt_id   = settings_get_target_vesc_id();

    if (settings_get_vesc_emulator()) {
        /* Synthetic source — runs a scripted drive cycle and injects into
         * vesc_rt_data. No CAN driver, no real polling. */
        vesc_rt_data_init(tgt_id, CONFIG_VESC_CAN_RT_INTERVAL_MS);
        vesc_sim_start();
        ESP_LOGW(TAG, "VESC EMULATOR active — no real CAN");
        /* Config menu backed by in-RAM defaults (no CAN in emulator mode). */
        vesc_config_init();
        vesc_ui_updater_start();
    } else if (vesc_link_bringup(ctrl_id, can_kbps)) {
        vesc_rt_data_init(tgt_id, CONFIG_VESC_CAN_RT_INTERVAL_MS);
        /* Unconditional: init only stores the target id and leaves the poll
         * inactive. The periodic poll still needs its Kconfig (below), but the
         * web editor's one-shot stats request needs the right target either way. */
        vesc_lisp_poll_init(tgt_id, CONFIG_VESC_CAN_LISP_INTERVAL_MS);
        vesc_lisp_console_init();
        /* ADC/PPM poller: inactive until the realtime viewer opens it. */
        vesc_io_data_init(tgt_id, 150);
        /* LISP code upload/read worker (used by the LISP editor screen). */
        vesc_lisp_code_init(tgt_id);
        /* LISP quick-action panel (swipe-out drawer driven by the master
         * LISP script). The reply id it embeds comes from the live transport:
         * our CAN node id, or the 255 sentinel on a BLE link. */
        vesc_lisp_panel_init(tgt_id);
        vesc_link_set_packet_handler(vesc_packet_dispatch);
        /* On a BLE link, work out whether the device we are attached to is the
         * controller itself or an adapter in front of it — the answer decides
         * whether requests are wrapped in COMM_FORWARD_CAN, and guessing wrong
         * means a link that connects and never answers. Registered first so
         * the second head's poll below already routes correctly. No-op on CAN. */
        vesc_rt_data_register_aux_loop(vesc_ble_link_probe_loop);
        /* Second head: broadcast STATUS_4 on CAN, polled over BLE — the hook
         * is a no-op in CAN mode. */
        vesc_rt_data_register_aux_loop(vesc_head2_poll_loop);
        vesc_rt_data_start();
        vesc_rt_data_start_task();
        /* Probe the downstream VESC's firmware version over CAN and pick the
         * matching config table. Reply routed via vesc_packet_dispatch. */
        vesc_config_init();
        vesc_config_probe_fw();
#if CONFIG_VESC_CAN_LISP_POLL_ENABLE
        /* start() only flips the active flag. The pumping happens inside the
         * single CAN-polling task spawned by vesc_rt_data_start_task() above —
         * see rt_task() in vesc_rt_data.c. */
        vesc_lisp_poll_start();
#endif
        {
            const vesc_link_kind_t lk = settings_get_vesc_link_kind();
            ESP_LOGI(TAG, "VESC link ready (%s), polling target ID %u (own ID %u)",
                     lk == VESC_LINK_KIND_BLE ? "BLE" :
                     lk == VESC_LINK_KIND_USB ? "USB" : "CAN", tgt_id, ctrl_id);
        }
        vesc_ui_updater_start();
        /* Hook the setters that drive the transport to live reconfig.
         * Registered after it is up so callbacks can never run before the
         * first bring-up. */
        settings_register_can_speed_cb(on_can_speed_changed);
        settings_register_controller_id_cb(on_controller_id_changed);
        settings_register_target_id_cb(on_target_id_changed);
        settings_register_vesc_link_cb(on_vesc_link_changed);
    } else {
        ESP_LOGW(TAG, "VESC link init failed — dashboard will show no data");
    }

#if CONFIG_C6_OTA_ENABLED
    c6_ota_status_t ota = c6_ota_check_and_update();
    if (ota == C6_OTA_STATUS_UPDATED) {
        ESP_LOGW(TAG, "C6 updated — restarting host to resync");
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();
    } else if (ota == C6_OTA_STATUS_FAILED) {
        ESP_LOGE(TAG, "C6 OTA failed — proceeding with current slave fw");
    }
    /* If OTA showed itself, drop it now that we're past the update phase. */
    ota_screen_hide();

    /* c6_ota.c populated the slave-version cache during the check above;
     * surface it on the Settings screen. */
    fw_info_set_c6(c6_ota_get_slave_version_str());
#endif

    /* NimBLE host on top of C6's BT controller (ESP-Hosted VHCI). Starts
     * advertising NUS so VESC Tool can connect over BLE and talk to the
     * VESC controller via the CAN bridge in vesc_packet_dispatch.
     *
     * ble_nus_init brings up the outbound ring buffer + TX task BEFORE
     * NimBLE so the first reply that lands during VESC Tool's handshake
     * already has somewhere to queue without back-pressuring the CAN
     * task. */
    boot_guard_stage("Bluetooth");
    ble_nus_init();
    if (ble_host_init() != ESP_OK) {
        ESP_LOGW(TAG, "BLE host init failed — VESC Tool over BLE unavailable");
    }
    /* Phone-side notifications/media overlay. ble_host_init already calls
     * notif_bridge_init for the GATT plumbing; this one wires the LVGL
     * toast widget on top so incoming notifications actually appear. */
    notif_toast_init();
    /* Dialog the phone raises when the firmware bundled in the APK is newer
     * than the one this board is running. */
    fw_prompt_init();

    /* Pedal-assist: load settings + bound cadence sensor from NVS and start the
     * control task. Safe to call regardless of CAN state — it only forwards a
     * current setpoint to the LISP arbiter when the CAN poll task is running. */
    pas_init();

    /* Wheel-speed sensor: load source setting + bound CSC sensor + local
     * trip/odometer from NVS, start the integrator and NVS-writer tasks, and
     * hook into trip_log (speed provider) + trip_persist (trip reset). */
    speed_sensor_init();

    /* JK-BMS pack monitor: re-bind the saved pack and let battery_calc use its
     * SOC / remaining Ah when the user picks "JK-BMS (BLE)" as the battery
     * source. Safe with no pack paired — everything simply reports stale. */
    bms_battery_init();

#if CONFIG_AA_ENABLE
    idle_screen_show("Android Auto", "Initialising Wi-Fi...");
#endif

    /* WiFi comes up on every board. On the AA head units it is the network
     * the phone joins for projection; everywhere it is how the on-device web
     * UI (/ota, /files, /lisp) and the Settings QR code are reachable.
     *
     * The probe is here because this is the tightest moment in the boot: lwIP
     * builds its mailboxes from INTERNAL memory (a FreeRTOS queue can be
     * touched from an ISR, so PSRAM is not an option), and it does so after
     * the UI, the BLE stack and every driver have taken their share. On the
     * S3, where DIRAM is 341 KB and the dashboard's statics alone are ~95 KB,
     * running dry here asserts inside tcpip_init and the board boot-loops with
     * "failed to create tcpip_thread mbox" — the number below is what tells
     * you how close the next feature puts you to that wall. */
    ESP_LOGI(TAG, "HEAP_PROBE: pre-wifi INTERNAL+8BIT free=%u largest=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    boot_guard_stage("Wi-Fi");
    ESP_ERROR_CHECK(wifi_manager_start());
    if (wifi_manager_wait_ready(30000) != ESP_OK) {
        ESP_LOGE(TAG, "wifi setup failed, halting");
#if CONFIG_AA_ENABLE
        idle_screen_show("Android Auto", "Wi-Fi setup failed");
#endif
        boot_guard_ready();
        return;
    }

    const wifi_ap_info_t *ap = wifi_manager_get_ap_info();
    if (ap) {
        ESP_LOGI(TAG, "AP \"%s\" psk \"%s\" bssid %s ch %u",
                 ap->ssid, ap->password, ap->bssid_str, (unsigned)ap->channel);
    }

    /* Wi-Fi debug bridge: live log + the same screenshot/touch commands the
     * serial bridge offers, over TCP. The point is the cable: while the phone
     * holds the USB port (firmware flashing over USB, the app's third update
     * path) there is no serial console to watch, and once the unit is behind
     * the dash there never will be. Needs only the netif, which is up here;
     * the log history it replays is already in log_capture from boot. No-op
     * stub unless CONFIG_DEBUG_WIFI_BRIDGE. */
#if CONFIG_DEBUG_WIFI_BRIDGE
    debug_wifi_start();
#endif

    /* mDNS hostname (CONFIG_WEB_MDNS_HOSTNAME) — makes the web UI reachable
     * as http://<hostname>.local/ and, on the AA boards, is what the Wireless
     * Helper APK looks the head unit up by. */
    ESP_ERROR_CHECK(mdns_advertise_start());

    /* Plain HTTP OTA server on the SoftAP, so scripts/ota_push.sh can hit
     * http://<gw>/ota from a laptop on the same AP. No-op when
     * CONFIG_OTA_HTTP_ENABLED is unset. */
    ota_http_start();
    /* Attach the web file manager (/files) to the OTA HTTP server — browse
     * /vescfs + microSD from any browser on the SoftAP. No-op if the server
     * didn't start. */
    files_http_register(ota_http_get_server());
    /* Web LISP editor (/lisp) on the same server — edit + upload the VESC's
     * LispBM script from a browser instead of the on-screen keyboard. */
    lisp_http_register(ota_http_get_server());

#if CONFIG_AA_ENABLE
#if CONNECTION_MODE == MODE_WIRELESS_HELPER
    ESP_ERROR_CHECK(tcp_server_start(AA_TCP_PORT));

    /* Display sink first — it captures the panel handle from BSP and waits
     * idle until first frame. Then the H.264 pipe; push() is a no-op until
     * the ring buffer is allocated, so it must be ready before the first
     * AVMediaIndication arrives. */
    if (display_video_init() != ESP_OK) {
        ESP_LOGW(TAG, "video sink failed — frames will be decoded but not shown");
    }
    if (h264_pipe_init() != ESP_OK) {
        ESP_LOGW(TAG, "H.264 decoder failed to start — video will be silent");
    }

    /* Hand off the AP credentials + our IP to the external D1 Mini ESP32
     * BT agent over UART1 (P4 GPIO 21/22 ↔ D1 Mini GPIO 16/17). The agent
     * uses these in the AA Wireless setup protocol so the phone joins our
     * SoftAP and connects back to TCP at the IP/port below.
     *
     * AP mode only — STA bench builds skip this since the dev's existing
     * laptop network already has its own credentials/topology. */
    if (ap) {
        /* bt_link_init drives BT_AGENT_RST/IO0 itself before bringing the
         * UART up — we no longer need to babysit the CH2104 auto-reset
         * transients with a blind delay here. */
        bt_link_init();
        /* If CONFIG_BT_AGENT_OTA_ENABLED, compare BT-VER: against expected
         * and reflash on mismatch / silence. No-op when disabled. */
        bt_agent_ota_check_and_update();
        /* bt_agent_ota_check_and_update parses the BT-VER:<v> line emitted
         * by the agent on boot; whether or not an OTA actually ran, the
         * version string is now available. Surface it on Settings.
         *
         * When OTA is disabled the check-and-update call is a no-op and
         * returns before the agent has had a chance to send BT-VER: over
         * UART — so poll for up to ~2 s (20×100 ms) before giving up.
         * Without this, the dashboard pinned "unknown" forever even when
         * the agent later printed its version in the next 500 ms. */
        const char *bt_ver = bt_agent_get_version();
        for (int i = 0; !bt_ver && i < 20; i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
            bt_ver = bt_agent_get_version();
        }
        fw_info_set_bt(bt_ver);
        esp_netif_t *ap_netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
        esp_netif_ip_info_t ap_ip = {0};
        if (ap_netif) esp_netif_get_ip_info(ap_netif, &ap_ip);
        char ip_str[16];
        snprintf(ip_str, sizeof(ip_str), IPSTR, IP2STR(&ap_ip.ip));
        bt_link_publish_wifi(ap->ssid, ap->password, ap->bssid_str,
                             ip_str, AA_TCP_PORT);
        /* Sync the user-controlled auto-reconnect flag to the agent. Re-sent
         * on every boot so a fresh agent (post-OTA or fresh-flash with empty
         * NVS) doesn't start paging the last phone against the user's wish. */
        bt_link_set_auto_reconnect(settings_get_aa_autoconnect());
        settings_register_aa_autoconnect_cb(on_aa_autoconnect_changed);
    }

    /* Compose a one-line status with our IP for the idle screen.
     * AP mode shows the SSID; STA mode shows the joined network IP. */
    char status_line[80];
    esp_netif_ip_info_t ip_info = {0};
    if (ap) {
        esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
        if (n) esp_netif_get_ip_info(n, &ip_info);
        snprintf(status_line, sizeof(status_line),
                 "AP %s | %d.%d.%d.%d | port %d",
                 ap->ssid, IP2STR(&ip_info.ip), AA_TCP_PORT);
    } else {
        esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (n) esp_netif_get_ip_info(n, &ip_info);
        snprintf(status_line, sizeof(status_line),
                 "%d.%d.%d.%d | port %d",
                 IP2STR(&ip_info.ip), AA_TCP_PORT);
    }
    idle_screen_set_info(status_line);
    aa_link_status_init();
    aa_link_status_set(AA_LINK_DISCONNECTED, "Tap Connect or start Android Auto on the phone");
    idle_screen_refresh();
    /* Now that we're actually listening, give the user a manual "Connect"
     * shortcut — pages the last paired phone over BT regardless of the
     * auto-reconnect toggle. Hidden during the earlier boot states. */
    idle_screen_set_connect_visible(true);

    ESP_LOGI(TAG, "head unit ready, waiting for Wireless Helper");
#elif CONNECTION_MODE == MODE_BT_CLASSIC
#error "MODE_BT_CLASSIC: not implemented yet (Stage 1 covers Mode B only)"
#else
#error "CONNECTION_MODE not set"
#endif  /* CONNECTION_MODE */
#else   /* !CONFIG_AA_ENABLE — VESC dashboard only */
    {
        esp_netif_ip_info_t ip_info = {0};
        esp_netif_t *n = esp_netif_get_handle_from_ifkey(ap ? "WIFI_AP_DEF"
                                                            : "WIFI_STA_DEF");
        if (n) esp_netif_get_ip_info(n, &ip_info);
        ESP_LOGI(TAG, "dashboard ready — web UI on http://" IPSTR "/ (%s.local)",
                 IP2STR(&ip_info.ip), CONFIG_WEB_MDNS_HOSTNAME);
    }
#endif  /* CONFIG_AA_ENABLE */
    boot_guard_ready();
}
