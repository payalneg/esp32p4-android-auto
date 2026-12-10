#include "ble_central_arb.h"

#include <string.h>

#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "host/ble_hs.h"

static const char *TAG = "ble_arb";

/* cadence sensor, wheel-speed sensor, VESC Express adapter, JK-BMS. */
#define ARB_MAX_SLOTS 4
/* Connect window when BOTH sensors are bound and waiting. NimBLE cancels the
 * attempt itself on expiry and reports a failed CONNECT to the owner, which
 * re-requests; the arbiter then hands the initiator to the other slot. */
#define ARB_WINDOW_MS 8000

/* One connection object is always left free for the peripheral role.
 *
 * The phone (navigator app, VESC Tool) dials in: it cannot be queued, and when
 * every slot is taken the controller just refuses the link — the phone then
 * shows "cannot connect" while the sensors look perfectly healthy. A central
 * client, by contrast, can wait: this arbiter retries it. So the four central
 * clients share at most MAX_CONNECTIONS - ARB_PERIPH_RESERVE slots.
 *
 * This is only half of the budget: the controller on the ESP32-C6 has its own
 * CONFIG_BT_LE_MAX_CONNECTIONS (3 by default in the ESP-Hosted slave firmware,
 * i.e. fewer than the host admits to having). Keep the two equal — see
 * tools/c6_slave_fw/sdkconfig.defaults.esp32c6. */
#define ARB_PERIPH_RESERVE 1

/* A connect can fail for reasons that never produce a GAP event of ours —
 * ble_gap_connect() returning BLE_HS_ENOMEM when no connection object is
 * free, or BLE_HS_EBUSY because a scan owned it — and a phone hanging up does
 * not notify us at all. Before this timer existed such a slot stayed "wanted"
 * forever and only a reboot brought the sensor back. */
#define ARB_RETRY_MS 2000

typedef struct {
    bool              used;
    ble_gap_event_fn *cb;
    bool              want;   /* client wants a connection */
    ble_addr_t        peer;
} arb_slot_t;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static arb_slot_t s_slots[ARB_MAX_SLOTS];
static int        s_nslots;
static bool       s_synced;
static uint8_t    s_own_addr_type;
static int        s_pending;        /* slot owning the in-flight connect; -1 = none */
static bool       s_pending_forever; /* the in-flight connect was issued with BLE_HS_FOREVER */
static bool       s_scan_suspended;
static int        s_next;           /* round-robin cursor */

static void arb_evaluate(void);

/* NimBLE's free connection objects. Every abortive path in arb_evaluate (and
 * the deferred retry) hinges on this: the stack is the only authority on how
 * many links can still be made. */
static int conn_free_slots(void)
{
    int free_slots = 0;
    for (uint16_t h = 0; h < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; h++) {
        struct ble_gap_conn_desc d;
        if (ble_gap_conn_find(h, &d) != 0) free_slots++;
    }
    return free_slots;
}

static void arb_retry_cb(void *arg)
{
    (void)arg;
    arb_evaluate();
}

static esp_timer_handle_t s_retry;

/* Forwards every GAP event to the owning client unchanged; on CONNECT it
 * first releases the initiator so the client's re-arm (or the other slot)
 * can immediately claim it. Runs on the NimBLE host task. */
static int arb_trampoline(struct ble_gap_event *event, void *arg)
{
    int id = (int)(intptr_t)arg;
    bool was_connect = false;

#if defined(BLE_GAP_EVENT_LINK_ESTAB)
    if (event->type == BLE_GAP_EVENT_LINK_ESTAB) was_connect = true;
#else
    if (event->type == BLE_GAP_EVENT_CONNECT) was_connect = true;
#endif

    if (was_connect) {
        portENTER_CRITICAL(&s_mux);
        if (s_pending == id) { s_pending = -1; s_pending_forever = false; }
        if (event->connect.status == 0) s_slots[id].want = false;
        portEXIT_CRITICAL(&s_mux);
    }

    int rc = s_slots[id].cb(event, NULL);

    /* After a connect resolved either way, give the initiator to whoever
     * still wants it (the owner re-requested inside its callback on failure;
     * on success the other slot may be waiting). */
    if (was_connect) arb_evaluate();
    return rc;
}

static void arb_evaluate(void)
{
    /* Cheap: the stack is the authority on how many links are still possible,
     * and asking it must not happen before the host is synced. */
    if (!s_synced) return;

    if (conn_free_slots() <= ARB_PERIPH_RESERVE) {
        /* Leave the last object to whatever dials in; the retry timer comes
         * back once one of them hangs up. */
        ESP_LOGD(TAG, "no free connection object (%d reserved for the phone) "
                      "— holding the central connects",
                 ARB_PERIPH_RESERVE);
        return;
    }

    portENTER_CRITICAL(&s_mux);
    if (!s_synced || s_scan_suspended || s_pending != -1) {
        portEXIT_CRITICAL(&s_mux);
        return;
    }
    int wanting = 0;
    for (int i = 0; i < s_nslots; i++) {
        if (s_slots[i].used && s_slots[i].want) wanting++;
    }
    if (wanting == 0) {
        portEXIT_CRITICAL(&s_mux);
        return;
    }
    int pick = -1;
    for (int k = 0; k < s_nslots; k++) {
        int i = (s_next + k) % s_nslots;
        if (s_slots[i].used && s_slots[i].want) { pick = i; break; }
    }
    ble_addr_t peer = s_slots[pick].peer;
    uint8_t own = s_own_addr_type;
    int32_t window = (wanting >= 2) ? ARB_WINDOW_MS : BLE_HS_FOREVER;
    /* Mark pending BEFORE the NimBLE call so a racing evaluate from another
     * task backs off; rolled back below if the call is refused. */
    s_pending = pick;
    s_pending_forever = (window == (int32_t)BLE_HS_FOREVER);
    s_next = (pick + 1) % s_nslots;
    portEXIT_CRITICAL(&s_mux);

    /* Explicit connect params instead of NimBLE's defaults: those scan for
     * the peer at 100 % duty (10 ms window in a 10 ms interval), and a bound
     * sensor is asleep most of the time the bike is parked — i.e. exactly
     * when the phone link is busy with a firmware update or the LISP editor.
     * A 30 ms window every 100 ms still catches a sensor advertising at ~1 Hz
     * within a few seconds of it waking, at a third of the radio time. The
     * connection itself keeps the standard 30–50 ms interval. */
    static const struct ble_gap_conn_params conn_params = {
        .scan_itvl           = BLE_GAP_SCAN_ITVL_MS(100),
        .scan_window         = BLE_GAP_SCAN_WIN_MS(30),
        .itvl_min            = BLE_GAP_INITIAL_CONN_ITVL_MIN,
        .itvl_max            = BLE_GAP_INITIAL_CONN_ITVL_MAX,
        .latency             = BLE_GAP_INITIAL_CONN_LATENCY,
        .supervision_timeout = BLE_GAP_INITIAL_SUPERVISION_TIMEOUT,
        .min_ce_len          = BLE_GAP_INITIAL_CONN_MIN_CE_LEN,
        .max_ce_len          = BLE_GAP_INITIAL_CONN_MAX_CE_LEN,
    };
    int rc = ble_gap_connect(own, &peer, window, &conn_params,
                             arb_trampoline, (void *)(intptr_t)pick);
    if (rc == 0) {
        ESP_LOGI(TAG, "slot %d connecting to "
                 "%02X:%02X:%02X:%02X:%02X:%02X (type %u, window %s)",
                 pick, peer.val[5], peer.val[4], peer.val[3],
                 peer.val[2], peer.val[1], peer.val[0],
                 (unsigned)peer.type,
                 window == (int32_t)BLE_HS_FOREVER ? "forever" : "bounded");
        return;
    }
    portENTER_CRITICAL(&s_mux);
    if (s_pending == pick) s_pending = -1;
    portEXIT_CRITICAL(&s_mux);

    /* A refused connect is retried by the timer every ARB_RETRY_MS; with a
     * permanently unsatisfiable wanter (a controller with a smaller link
     * budget than the host's MAX_CONNECTIONS, say) that would be a two-second
     * log spam for ever. One line per 10 s tells the story. */
    static int64_t  s_last_warn_us;
    static unsigned s_warn_suppressed;
    int64_t now = esp_timer_get_time();
    bool    say = (now - s_last_warn_us > 10000000);

    if (rc == BLE_HS_EALREADY || rc == BLE_HS_EBUSY) {
        /* A scan or a racing attempt owns the initiator — the next GAP event
         * (DISC_COMPLETE / CONNECT) re-evaluates. */
        ESP_LOGD(TAG, "initiator busy (rc=%d), will retry on next event", rc);
    } else if (rc == BLE_HS_ENOMEM) {
        /* No connection object left even though the stack said there was one
         * a moment ago (or the controller has a smaller budget than the host
         * — see ARB_PERIPH_RESERVE). The retry timer picks it up. */
        if (say) {
            ESP_LOGW(TAG, "ble_gap_connect: no resources (slot %d, x%u) — retrying",
                     pick, s_warn_suppressed + 1);
            s_last_warn_us = now;
            s_warn_suppressed = 0;
        } else {
            s_warn_suppressed++;
        }
    } else {
        if (say) {
            ESP_LOGW(TAG, "ble_gap_connect rc=%d (slot %d, x%u) — retrying",
                     rc, pick, s_warn_suppressed + 1);
            s_last_warn_us = now;
            s_warn_suppressed = 0;
        } else {
            s_warn_suppressed++;
        }
    }
}

/* ---------- public API ---------- */

void ble_arb_init(void)
{
    s_pending = -1;
    if (s_retry == NULL) {
        const esp_timer_create_args_t args = {
            .callback = arb_retry_cb,
            .name     = "ble_arb_retry",
        };
        if (esp_timer_create(&args, &s_retry) == ESP_OK) {
            esp_timer_start_periodic(s_retry, ARB_RETRY_MS * 1000ULL);
        } else {
            ESP_LOGW(TAG, "retry timer create failed — a failed connect will "
                          "wait for the next GAP event");
        }
    }
}

void ble_arb_on_sync(uint8_t own_addr_type)
{
    portENTER_CRITICAL(&s_mux);
    s_own_addr_type = own_addr_type;
    s_synced = true;
    portEXIT_CRITICAL(&s_mux);
    /* Clients arm their connects from their own on_ble_sync hooks, which
     * ble_host calls right after this one. */
}

int ble_arb_register(ble_gap_event_fn *cb)
{
    if (cb == NULL || s_nslots >= ARB_MAX_SLOTS) return -1;
    int id = s_nslots++;
    s_slots[id].used = true;
    s_slots[id].cb = cb;
    s_slots[id].want = false;
    return id;
}

void ble_arb_want_connect(int id, const ble_addr_t *peer)
{
    if (id < 0 || id >= s_nslots || peer == NULL) return;
    portENTER_CRITICAL(&s_mux);
    s_slots[id].want = true;
    s_slots[id].peer = *peer;
    bool already_ours = (s_pending == id);
    /* If the OTHER slot pends with BLE_HS_FOREVER (it was the only wanter
     * when its connect was issued), that attempt would starve us until its
     * sensor wakes — break it; its owner re-requests from the failed-CONNECT
     * callback and both slots then rotate on bounded windows. */
    bool demote = (s_pending != -1 && !already_ours && s_pending_forever);
    portEXIT_CRITICAL(&s_mux);
    if (demote) {
        ble_gap_conn_cancel();
    } else if (!already_ours) {
        arb_evaluate();
    }
}

void ble_arb_stop_connect(int id)
{
    if (id < 0 || id >= s_nslots) return;
    portENTER_CRITICAL(&s_mux);
    s_slots[id].want = false;
    bool cancel = (s_pending == id);
    portEXIT_CRITICAL(&s_mux);
    if (cancel) {
        /* The cancel completion arrives as a failed CONNECT through the
         * trampoline, which clears s_pending and re-evaluates. */
        ble_gap_conn_cancel();
    }
}

void ble_arb_scan_suspend(void)
{
    portENTER_CRITICAL(&s_mux);
    s_scan_suspended = true;
    bool cancel = (s_pending != -1);
    portEXIT_CRITICAL(&s_mux);
    if (cancel) {
        ble_gap_conn_cancel();
    }
}

void ble_arb_scan_resume(void)
{
    portENTER_CRITICAL(&s_mux);
    s_scan_suspended = false;
    portEXIT_CRITICAL(&s_mux);
    arb_evaluate();
}

void ble_arb_get_stats(ble_arb_stats_t *out)
{
    if (out == NULL) return;
    int wanting = 0;
    portENTER_CRITICAL(&s_mux);
    for (int i = 0; i < s_nslots; i++) {
        if (s_slots[i].used && s_slots[i].want) wanting++;
    }
    out->slots          = s_nslots;
    out->wanting        = wanting;
    out->pending        = s_pending;
    out->scan_suspended = s_scan_suspended;
    out->reserve        = ARB_PERIPH_RESERVE;
    portEXIT_CRITICAL(&s_mux);
    out->free_conn = conn_free_slots();
}
