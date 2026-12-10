#include "boot_guard.h"
#include "nimble/nimble_npl.h"
#include "ble_host.h"

#include <string.h>

#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32P4
#include "esp_hosted.h"
#include "esp_hosted_misc.h"
#endif
#include "esp_log.h"
#include "esp_timer.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "ble_cadence_client.h"
#include "ble_central_arb.h"
#include "ble_speed_client.h"
#include "ble_vesc_client.h"
#include "ble_bms_client.h"
#include "ble_nus.h"
#include "notif_bridge.h"

/* Nordic UART Service UUID, NimBLE LE byte order — same value as the
 * one declared in ble_nus.c (kept in sync manually; only used for adv). */
static const ble_uuid128_t NUS_SVC_UUID_ADV = BLE_UUID128_INIT(
    0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0,
    0x93, 0xF3, 0xA3, 0xB5, 0x01, 0x00, 0x40, 0x6E);

static const char *TAG = "ble_host";

#define DEVICE_NAME "SuperVESCDisplay"

/* Peripheral (adv-initiated) links only — the central links (cadence sensor,
 * wheel speed / speed sensor, the VESC Express adapter in BLE link mode, and
 * the JK-BMS battery monitor) have their own GAP callbacks in
 * ble_cadence_client / ble_speed_client / ble_vesc_client / ble_bms_client
 * (shared connect-initiator via ble_central_arb) and never land here. Two
 * peers can be up at once (phone app + VESC Tool); the remaining NimBLE conn
 * slots (CONFIG_BT_NIMBLE_MAX_CONNECTIONS) stay reserved for those four. */
#define MAX_PERIPH_LINKS 2

/* Advertising is retried on this period, because its failure is silent and
 * self-perpetuating: ble_gap_adv_start() refuses to start a connectable
 * advertiser while every connection object is taken (BLE_HS_ENOMEM), and a
 * phone that cannot connect generates no GAP event of ours — so before this
 * timer the head unit could stay unfindable until the sensors happened to
 * drop. Cheap: it no-ops while advertising is up. */
#define ADV_RETRY_MS 2000

static esp_timer_handle_t s_adv_retry;

static uint8_t       s_own_addr_type;
static bool          s_started;
static volatile bool s_connected;
static uint8_t       s_periph_links;

bool ble_host_is_connected(void)
{
    return s_connected;
}

static void start_advertising(void);

/* Fan a single NimBLE register callback out to every co-resident GATT
 * service. NimBLE only takes one `gatts_register_cb`, so we proxy. */
static void gatts_register_dispatcher(struct ble_gatt_register_ctxt *ctxt,
                                      void *arg)
{
    ble_nus_gatts_register_cb(ctxt, arg);
    notif_bridge_gatts_register_cb(ctxt, arg);
}

/* How many phones (or VESC Tools) are actually connected to us.
 *
 * Counted by asking the stack rather than by adding and subtracting on
 * events: one missed disconnect used to leave the count permanently high,
 * and since it decides whether to keep advertising, the head unit then
 * quietly stopped being findable. */
static uint8_t count_periph_links(void)
{
    uint8_t n = 0;
    for (uint16_t h = 0; h < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; h++) {
        struct ble_gap_conn_desc d;
        if (ble_gap_conn_find(h, &d) != 0) continue;
        if (d.role == BLE_GAP_ROLE_SLAVE) n++;
    }
    return n;
}

static void adv_retry_cb(void *arg)
{
    (void)arg;
    if (s_periph_links >= MAX_PERIPH_LINKS) return;
    s_periph_links = count_periph_links();
    if (s_periph_links < MAX_PERIPH_LINKS) start_advertising();
}

/* One phone, one link.
 *
 * A phone can end up asking twice — Android's autoConnect queue and an
 * explicit connect racing each other — and then two links from the same
 * address are up at once. Both subscribe, both write, and the bridge binding
 * flips between them: on the bench that showed up as a panel that never got
 * a single position while the app was sure it was connected. The older link
 * is the stale one by definition, so it goes.
 *
 * Peripheral links only: a sensor we dialled out to as a central is a
 * different matter entirely. */
static void drop_older_link_from_same_peer(uint16_t fresh)
{
    struct ble_gap_conn_desc now;
    if (ble_gap_conn_find(fresh, &now) != 0) return;
    if (now.role != BLE_GAP_ROLE_SLAVE) return;

    for (uint16_t h = 0; h < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; h++) {
        if (h == fresh) continue;
        struct ble_gap_conn_desc other;
        if (ble_gap_conn_find(h, &other) != 0) continue;
        if (other.role != BLE_GAP_ROLE_SLAVE) continue;
        if (memcmp(&other.peer_id_addr, &now.peer_id_addr,
                   sizeof(other.peer_id_addr)) != 0) {
            continue;
        }
        ESP_LOGW(TAG, "same phone on conn=%u and conn=%u — dropping the older",
                 (unsigned)h, (unsigned)fresh);
        ble_gap_terminate(h, BLE_ERR_REM_USER_CONN_TERM);
    }
}

static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
#if defined(BLE_GAP_EVENT_LINK_ESTAB)
    case BLE_GAP_EVENT_LINK_ESTAB:
#else
    case BLE_GAP_EVENT_CONNECT:
#endif
        if (event->connect.status == 0) {
            drop_older_link_from_same_peer(event->connect.conn_handle);
            s_periph_links = count_periph_links();
            struct ble_gap_conn_desc who;
            if (ble_gap_conn_find(event->connect.conn_handle, &who) == 0) {
                /* The address too: two links from one phone look like two
                 * different peers when Android rotates its private address,
                 * and that is worth seeing in the log rather than guessing. */
                ESP_LOGI(TAG, "GAP connect, conn=%u (links=%u) peer=%02x:%02x:"
                              "%02x:%02x:%02x:%02x type=%u id=%02x:%02x:%02x:"
                              "%02x:%02x:%02x",
                         (unsigned)event->connect.conn_handle,
                         (unsigned)s_periph_links,
                         who.peer_ota_addr.val[5], who.peer_ota_addr.val[4],
                         who.peer_ota_addr.val[3], who.peer_ota_addr.val[2],
                         who.peer_ota_addr.val[1], who.peer_ota_addr.val[0],
                         (unsigned)who.peer_ota_addr.type,
                         who.peer_id_addr.val[5], who.peer_id_addr.val[4],
                         who.peer_id_addr.val[3], who.peer_id_addr.val[2],
                         who.peer_id_addr.val[1], who.peer_id_addr.val[0]);
            } else {
                ESP_LOGI(TAG, "GAP connect, conn=%u (links=%u)",
                         (unsigned)event->connect.conn_handle,
                         (unsigned)s_periph_links);
            }
            s_connected = true;
            if (!boot_guard_recovery()) ble_nus_on_connect(event->connect.conn_handle);
            notif_bridge_on_connect(event->connect.conn_handle);
            /* NimBLE stops advertising on connect; keep advertising while a
             * second peripheral slot is free so VESC Tool can connect
             * alongside the phone (and vice versa). */
            if (s_periph_links < MAX_PERIPH_LINKS) start_advertising();
        } else {
            ESP_LOGW(TAG, "GAP connect failed, status=%d",
                     event->connect.status);
            start_advertising();
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        s_periph_links = count_periph_links();
        ESP_LOGI(TAG, "GAP disconnect, conn=%u reason=%d (links=%u)",
                 (unsigned)event->disconnect.conn.conn_handle,
                 event->disconnect.reason, (unsigned)s_periph_links);
        s_connected = s_periph_links > 0;
        if (!boot_guard_recovery()) ble_nus_on_disconnect(event->disconnect.conn.conn_handle);
        notif_bridge_on_disconnect(event->disconnect.conn.conn_handle);
        start_advertising();
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        ESP_LOGI(TAG, "adv complete, reason=%d", event->adv_complete.reason);
        start_advertising();
        return 0;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "MTU update, conn=%u mtu=%u",
                 (unsigned)event->mtu.conn_handle,
                 (unsigned)event->mtu.value);
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        ESP_LOGI(TAG, "subscribe, conn=%u attr=%u cur_notify=%d",
                 (unsigned)event->subscribe.conn_handle,
                 (unsigned)event->subscribe.attr_handle,
                 event->subscribe.cur_notify);
        /* Gate NUS forwarding on a real subscription so a notifications-only
         * peer doesn't get spammed with VESC RT-poll responses. Ignored for
         * non-NUS handles (NotifBridge). */
        if (!boot_guard_recovery()) ble_nus_on_subscribe(event->subscribe.conn_handle,
                             event->subscribe.attr_handle,
                             event->subscribe.cur_notify);
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE:
        ESP_LOGD(TAG, "conn update, status=%d", event->conn_update.status);
        return 0;

    case BLE_GAP_EVENT_NOTIFY_TX:
        if (event->notify_tx.status != 0) {
            /* On a congested or flaky link EVERY notification completion lands
             * here with status=ENOMEM(6). This callback runs in the NimBLE host
             * task (prio configMAX-4 = 21, far above the prio-6 LVGL worker), so
             * logging each one — synchronous console write + PSRAM ring copy
             * under a spinlock — lets this high-prio task drown the CPU in
             * logging instead of draining the BLE event queue, starving the UI
             * (the dashboard visibly freezes). Aggregate to one line/sec. */
            static int64_t  s_last_us;
            static unsigned s_suppressed;
            s_suppressed++;
            int64_t now = esp_timer_get_time();
            if (now - s_last_us > 1000000) {
                ESP_LOGW(TAG, "notify_tx err: status=%d attr=%u (x%u in last %lld ms)",
                         event->notify_tx.status,
                         (unsigned)event->notify_tx.attr_handle,
                         s_suppressed,
                         s_last_us ? (now - s_last_us) / 1000 : 0);
                s_last_us = now;
                s_suppressed = 0;
            }
        }
        return 0;

    default:
        return 0;
    }
}

static void start_advertising(void)
{
    if (ble_gap_adv_active()) return;
    /* Adv data carries flags + the NUS service UUID-128 — VESC Tool and
     * similar apps filter scans by this UUID and won't show the device
     * if it's not advertised. UUID-128 (18 B) + flags (3 B) leaves no
     * room for the 16-char device name in the 31-byte adv payload, so
     * the name moves to the scan response. */
    struct ble_hs_adv_fields adv = { 0 };
    adv.flags          = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    adv.uuids128       = (ble_uuid128_t *)&NUS_SVC_UUID_ADV;
    adv.num_uuids128   = 1;
    adv.uuids128_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&adv);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_set_fields rc=%d", rc);
        return;
    }

    struct ble_hs_adv_fields rsp = { 0 };
    const char *name = ble_svc_gap_device_name();
    rsp.name             = (uint8_t *)name;
    rsp.name_len         = strlen(name);
    rsp.name_is_complete = 1;
    rsp.tx_pwr_lvl_is_present = 1;
    rsp.tx_pwr_lvl            = BLE_HS_ADV_TX_PWR_LVL_AUTO;
    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_rsp_set_fields rc=%d", rc);
        return;
    }

    struct ble_gap_adv_params params = { 0 };
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER,
                           &params, gap_event_cb, NULL);
    if (rc != 0) {
        /* ENOMEM here means "no connection object free" — the link budget is
         * full, not the advertiser broken. Either way the retry timer will
         * pick it up. */
        ESP_LOGW(TAG, "ble_gap_adv_start rc=%d (%s) — will retry",
                 rc, rc == BLE_HS_ENOMEM ? "no free connection object" : "busy");
        return;
    }
    ESP_LOGI(TAG, "advertising as \"%s\" (NUS in adv, name in scan rsp)",
             name);
}

static void on_reset_cb(int reason)
{
    ESP_LOGW(TAG, "host reset, reason=%d", reason);
}

static struct ble_npl_callout s_health_callout;
static void health_event(struct ble_npl_event *event)
{
    (void)event;
    boot_guard_ble_tick();
    ble_npl_callout_reset(&s_health_callout, ble_npl_time_ms_to_ticks32(1000));
}

static void on_sync_cb(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "ensure_addr rc=%d", rc);
        return;
    }
    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "id_infer_auto rc=%d", rc);
        return;
    }

    uint8_t addr[6] = { 0 };
    ble_hs_id_copy_addr(s_own_addr_type, addr, NULL);
    ESP_LOGI(TAG, "BLE addr %02X:%02X:%02X:%02X:%02X:%02X",
             addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);

    start_advertising();

    if (s_adv_retry == NULL) {
        const esp_timer_create_args_t args = {
            .callback = adv_retry_cb,
            .name     = "ble_adv_retry",
        };
        if (esp_timer_create(&args, &s_adv_retry) == ESP_OK) {
            esp_timer_start_periodic(s_adv_retry, ADV_RETRY_MS * 1000ULL);
        }
    }

    if (boot_guard_recovery()) return;

    /* Dual-role: now that the stack is synced and the own address type is
     * known, let the sensor central clients (re)connect to their bound
     * sensors. The arbiter must learn the address type first — the clients'
     * hooks immediately request connects through it. Scanning/connecting
     * runs concurrently with advertising. */
    ble_arb_on_sync(s_own_addr_type);
    ble_cadence_on_ble_sync(s_own_addr_type);
    ble_speed_on_ble_sync(s_own_addr_type);
    ble_vesc_on_ble_sync(s_own_addr_type);
    ble_bms_on_ble_sync(s_own_addr_type);
}

static void host_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "NimBLE host task running");
    nimble_port_run();              /* blocks until nimble_port_stop */
    nimble_port_freertos_deinit();
}

esp_err_t ble_host_init(void)
{
    if (s_started) {
        return ESP_OK;
    }

    /* NimBLE logs every GATT notify at INFO ("GATT procedure initiated:
     * notify; att_handle=..."). With CAN data streaming over NUS that's a
     * notify every ~50ms — pure spam. Drop the stack's INFO chatter while
     * keeping its WARN/ERROR. Our own logs use TAG "ble_host", unaffected. */
    esp_log_level_set("NimBLE", ESP_LOG_WARN);

    esp_err_t err;
#if CONFIG_IDF_TARGET_ESP32P4
    /* The P4 has no radio: the controller lives on the on-board ESP32-C6 and
     * NimBLE reaches it over a virtual HCI on the SDIO link. The SDIO
     * transport is already up via c6_ota's esp_hosted_init/connect_to_slave;
     * these two calls are the BT-specific bring-up step. Boards whose chip has
     * its own radio (ESP32-S3) skip this — nimble_port_init() initialises and
     * enables the on-chip controller itself when CONFIG_BT_CONTROLLER_ENABLED
     * is set. */
    err = esp_hosted_bt_controller_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hosted_bt_controller_init: %s", esp_err_to_name(err));
        return err;
    }
    err = esp_hosted_bt_controller_enable();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hosted_bt_controller_enable: %s", esp_err_to_name(err));
        return err;
    }
#endif

    err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init: %s", esp_err_to_name(err));
        return err;
    }

    ble_hs_cfg.reset_cb         = on_reset_cb;
    ble_hs_cfg.sync_cb          = on_sync_cb;
    ble_hs_cfg.gatts_register_cb = gatts_register_dispatcher;

    /* Standard GAP / GATT services + NUS + NotifBridge. Order matters:
     * ble_svc_*_init must run before ble_gatts_count_cfg/add_svcs. */
    ble_svc_gap_init();
    ble_svc_gatt_init();

    notif_bridge_init();
    if (!boot_guard_recovery()) {
        ble_arb_init();
        ble_cadence_client_init();
        ble_speed_client_init();
        ble_vesc_client_init();
        ble_bms_client_init();
    }

    const struct ble_gatt_svc_def *nus_svcs   = ble_nus_get_svcs();
    const struct ble_gatt_svc_def *bridge_svcs = notif_bridge_get_svcs();
    int rc = ble_gatts_count_cfg(nus_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_count_cfg (nus) rc=%d", rc);
        return ESP_FAIL;
    }
    rc = ble_gatts_count_cfg(bridge_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_count_cfg (bridge) rc=%d", rc);
        return ESP_FAIL;
    }
    rc = ble_gatts_add_svcs(nus_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_add_svcs (nus) rc=%d", rc);
        return ESP_FAIL;
    }
    rc = ble_gatts_add_svcs(bridge_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_add_svcs (bridge) rc=%d", rc);
        return ESP_FAIL;
    }

    rc = ble_svc_gap_device_name_set(DEVICE_NAME);
    if (rc != 0) {
        ESP_LOGW(TAG, "device_name_set rc=%d", rc);
    }

    ble_npl_callout_init(&s_health_callout, nimble_port_get_dflt_eventq(), health_event, NULL);
    boot_guard_ble_tick();
    ble_npl_callout_reset(&s_health_callout, ble_npl_time_ms_to_ticks32(1000));
    nimble_port_freertos_init(host_task);
    s_started = true;
    ESP_LOGI(TAG, "NimBLE host started");
    return ESP_OK;
}
