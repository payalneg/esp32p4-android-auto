/*
 * Side-by-side parity test: ESP32-P4 (vesc_battery_calc.c + dev_settings.c)
 * vs Raspberry Pi (rpi_vesc.c + settings_wrapper.c).
 *
 * Gold standard = ESP32-P4.
 */
#include "test_harness.h"
#include "test_esp_shim.h"
#include "ui_sink.h"

#include "dev_settings.h"
#include "vesc_battery_calc.h"
#define BATTERY_CALC_MODE_DIRECT _sw_BATTERY_CALC_MODE_DIRECT
#define BATTERY_CALC_MODE_SMART  _sw_BATTERY_CALC_MODE_SMART
#include "settings_wrapper.h"
#undef BATTERY_CALC_MODE_DIRECT
#undef BATTERY_CALC_MODE_SMART
#include "rpi_vesc.h"
#include "vesc_can/buffer.h"

#include <math.h>
#include <string.h>

/* Test hooks exposed by rpi_vesc.c under -DRPI_UNIT_TEST */
void rpi_vesc_test_reset(void);
void rpi_vesc_test_ui_tick(void);

#define COMM_GET_VALUES                 4
#define COMM_GET_VALUES_SETUP_SELECTIVE 51

#define MASK_TEMP_MOS           (1U << 0)
#define MASK_TEMP_MOTOR         (1U << 1)
#define MASK_CURRENT_MOTOR      (1U << 2)
#define MASK_CURRENT_IN         (1U << 3)
#define MASK_DUTY_NOW           (1U << 4)
#define MASK_RPM                (1U << 5)
#define MASK_SPEED              (1U << 6)
#define MASK_V_IN               (1U << 7)
#define MASK_BATTERY_LEVEL      (1U << 8)
#define MASK_AMP_HOURS          (1U << 9)
#define MASK_AMP_HOURS_CHARGED  (1U << 10)
#define MASK_WATT_HOURS         (1U << 11)
#define MASK_WATT_HOURS_CHARGED (1U << 12)
#define MASK_TACHOMETER_ABS     (1U << 14)
#define MASK_FAULT_CODE         (1U << 16)
#define MASK_BATTERY_WH         (1U << 19)
#define MASK_ODOMETER           (1U << 20)
#define MASK_UPTIME_MS          (1U << 21)

static void set_both_mode_and_cap(battery_calc_mode_t mode, float cap_ah)
{
    settings_set_battery_calc_mode(mode);
    settings_set_battery_capacity(cap_ah);
    settings_wrapper_set_battery_calc_mode((uint8_t)mode);
    settings_wrapper_set_battery_capacity(cap_ah);
}

static int build_setup_selective(uint8_t *buf, float v_in, float batt_level,
                                 float ah, float ah_chg,
                                 float wh, float wh_chg,
                                 float tach_m, float batt_wh,
                                 float speed_ms, float erpm)
{
    uint32_t mask = MASK_TEMP_MOS | MASK_TEMP_MOTOR | MASK_CURRENT_MOTOR | MASK_CURRENT_IN |
                    MASK_DUTY_NOW | MASK_RPM | MASK_SPEED | MASK_V_IN | MASK_BATTERY_LEVEL |
                    MASK_AMP_HOURS | MASK_AMP_HOURS_CHARGED | MASK_WATT_HOURS |
                    MASK_WATT_HOURS_CHARGED | MASK_TACHOMETER_ABS | MASK_FAULT_CODE |
                    MASK_BATTERY_WH | MASK_ODOMETER | MASK_UPTIME_MS;
    int32_t ind = 0;
    buf[ind++] = COMM_GET_VALUES_SETUP_SELECTIVE;
    buffer_append_uint32(buf, mask, &ind);
    buffer_append_float16(buf, 34.5f, 1e1f, &ind);      /* temp_mos */
    buffer_append_float16(buf, 41.0f, 1e1f, &ind);      /* temp_motor */
    buffer_append_float32(buf, 22.0f, 1e2f, &ind);      /* current_motor */
    buffer_append_float32(buf, 12.5f, 1e2f, &ind);      /* current_in */
    buffer_append_float16(buf, 0.45f, 1e3f, &ind);      /* duty */
    buffer_append_float32(buf, erpm, 1e0f, &ind);       /* rpm */
    buffer_append_float32(buf, speed_ms, 1e3f, &ind);   /* speed m/s */
    buffer_append_float16(buf, v_in, 1e1f, &ind);       /* v_in */
    buffer_append_float16(buf, batt_level, 1e3f, &ind); /* battery_level 0..1 */
    buffer_append_float32(buf, ah, 1e4f, &ind);         /* amp_hours */
    buffer_append_float32(buf, ah_chg, 1e4f, &ind);     /* amp_hours_charged */
    buffer_append_float32(buf, wh, 1e4f, &ind);         /* watt_hours */
    buffer_append_float32(buf, wh_chg, 1e4f, &ind);     /* watt_hours_charged */
    buffer_append_float32(buf, tach_m, 1e3f, &ind);     /* tachometer_abs (m) */
    buf[ind++] = 0;                                     /* fault */
    buffer_append_float32(buf, batt_wh, 1e3f, &ind);    /* battery_wh */
    buffer_append_uint32(buf, 123456, &ind);            /* odometer (m) */
    buffer_append_uint32(buf, 90000, &ind);             /* uptime_ms */
    return (int)ind;
}

static void reset_env(void)
{
    test_nvs_reset();
    test_clock_set_ms(10000);
    test_lv_reset();
    ui_sink_reset();
    settings_init();
    battery_calc_init();
    battery_calc_set_bms_cb(ui_sink_bms_provider);
    rpi_vesc_test_reset();
}

static void test_direct_mode_parity(void)
{
    reset_env();
    set_both_mode_and_cap(BATTERY_CALC_MODE_DIRECT, 20.0f);

    /* VESC reports battery_level=0.73 (73%), ah=1.5, ah_charged=0.2,
     * wh=200, wh_charged=20, tach_abs=10000m (10km), battery_wh=540Wh */
    uint8_t pkt[128];
    int len = build_setup_selective(pkt, 54.6f, 0.73f, 1.5f, 0.2f,
                                    200.0f, 20.0f, 10000.0f, 540.0f, 7.0f, 1500.0f);

    /* Reference ESP32-P4 */
    float esp_pct = battery_calc_display_percentage(0.73f, 1.5f, 0.2f);
    float esp_ah  = battery_calc_display_amp_hours(0.73f, 1.5f, 0.2f);
    /* Direct range = left_wh * (dist_m / 1000) / (used_wh - regen_wh) = 540 * 10 / 180 = 30.0 km */
    float esp_rng = 540.0f * (10000.0f / 1000.0f) / (200.0f - 20.0f);

    /* RPi */
    rpi_vesc_feed_packet(pkt, len);
    rpi_vesc_test_ui_tick();

    ASSERT_NEAR(esp_pct, g_ui.battery_proc, 0.2f);
    ASSERT_NEAR(esp_ah,  g_ui.amp_hours,    0.05f);
    ASSERT_NEAR(esp_rng, g_ui.range,        0.2f);
    ASSERT_NEAR(34.5f,   g_ui.battery_temp, 0.2f);

    /* AA HUD & battery_pack must also agree with ESP32-P4 Direct mode */
    float spd = 0; int hud_pct = -1; bool hud_ok = false; bool cc = false;
    rpi_vesc_get_hud(&spd, &hud_pct, &hud_ok, &cc);
    ASSERT_TRUE(hud_ok);
    ASSERT_EQ_INT(73, hud_pct);

    int pack_soc = -1; float pack_v = 0, pack_ah = 0; bool pack_ok = false;
    rpi_vesc_get_battery_pack(&pack_soc, &pack_v, &pack_ah, &pack_ok);
    ASSERT_TRUE(pack_ok);
    ASSERT_EQ_INT(73, pack_soc);
    ASSERT_NEAR(esp_ah, pack_ah, 0.05f);
}

static void test_smart_mode_regen_parity(void)
{
    reset_env();
    set_both_mode_and_cap(BATTERY_CALC_MODE_SMART, 20.0f);

    /* Seed smart calc at 100% (20 Ah), then consume 5.0 Ah and regen 1.0 Ah => net 4.0 Ah => 16.0 Ah (80%) */
    battery_calc_reset(100.0f, 20.0f);
    /* First tick establishes baseline at net=0 */
    (void)battery_calc_display_percentage(0.95f, 0.0f, 0.0f);
    /* Second tick: net = 5.0 - 1.0 = 4.0 Ah consumed -> 16.0 Ah left = 80.0% */
    float esp_pct = battery_calc_display_percentage(0.65f, 5.0f, 1.0f);
    float esp_ah  = battery_calc_display_amp_hours(0.65f, 5.0f, 1.0f);

    uint8_t pkt[128];
    int len = build_setup_selective(pkt, 52.0f, 0.65f, 5.0f, 1.0f,
                                    250.0f, 50.0f, 8000.0f, 800.0f, 6.0f, 1200.0f);
    rpi_vesc_feed_packet(pkt, len);
    rpi_vesc_test_ui_tick();

    ASSERT_NEAR(esp_pct, g_ui.battery_proc, 0.2f);
    ASSERT_NEAR(esp_ah,  g_ui.amp_hours,    0.05f);

    /* HUD must also reflect net Ah (80%), NOT gross Ah (75%) */
    int hud_pct = -1; bool hud_ok = false;
    rpi_vesc_get_hud(NULL, &hud_pct, &hud_ok, NULL);
    ASSERT_TRUE(hud_ok);
    ASSERT_EQ_INT(80, hud_pct);
}

static void test_bms_mode_online_and_offline_parity(void)
{
    reset_env();
    set_both_mode_and_cap(BATTERY_CALC_MODE_BMS, 20.0f);

    /* Case A: VESC connected, BMS ONLINE & fresh */
    bms_telem_t bms = {0};
    bms.connected    = true;
    bms.fresh        = true;
    bms.soc          = 64.0f;
    bms.remaining_ah = 12.8f;
    bms.full_ah      = 20.0f;
    bms.voltage      = 53.2f;
    ui_sink_set_bms(&bms);

    uint8_t pkt[128];
    int len = build_setup_selective(pkt, 53.0f, 0.90f, 2.0f, 0.0f,
                                    100.0f, 0.0f, 5000.0f, 900.0f, 5.0f, 1000.0f);

    float esp_pct = battery_calc_display_percentage(0.90f, 2.0f, 0.0f);
    float esp_ah  = battery_calc_display_amp_hours(0.90f, 2.0f, 0.0f);

    rpi_vesc_feed_packet(pkt, len);
    rpi_vesc_test_ui_tick();

    ASSERT_NEAR(esp_pct, g_ui.battery_proc, 0.1f);
    ASSERT_NEAR(esp_ah,  g_ui.amp_hours,    0.05f);

    /* AA HUD & battery_pack MUST show BMS SOC (64%), NOT VESC (90%)! */
    int hud_pct = -1; bool hud_ok = false;
    rpi_vesc_get_hud(NULL, &hud_pct, &hud_ok, NULL);
    ASSERT_TRUE(hud_ok);
    ASSERT_EQ_INT(64, hud_pct);

    int pack_soc = -1; float pack_ah = 0; bool pack_ok = false;
    rpi_vesc_get_battery_pack(&pack_soc, NULL, &pack_ah, &pack_ok);
    ASSERT_TRUE(pack_ok);
    ASSERT_EQ_INT(64, pack_soc);
    ASSERT_NEAR(12.8f, pack_ah, 0.05f);

    /* Case B: VESC connected, BMS OFFLINE -> ESP32-P4 shows NaN for SOC, Ah, AND Range */
    ui_sink_clear_bms();
    float esp_off_pct = battery_calc_display_percentage(0.90f, 2.0f, 0.0f);
    float esp_off_ah  = battery_calc_display_amp_hours(0.90f, 2.0f, 0.0f);
    ASSERT_NAN(esp_off_pct);
    ASSERT_NAN(esp_off_ah);

    rpi_vesc_test_ui_tick();
    ASSERT_NAN(g_ui.battery_proc);
    ASSERT_NAN(g_ui.amp_hours);
    ASSERT_NAN(g_ui.range);

    /* HUD must report batt_valid=false when BMS is offline in BMS mode */
    rpi_vesc_get_hud(NULL, &hud_pct, &hud_ok, NULL);
    ASSERT_FALSE(hud_ok);

    /* Case C: VESC DISCONNECTED, BMS ONLINE -> BMS still drives SOC & Ah & HUD */
    test_clock_advance_ms(6000); /* past freshness window */
    ui_sink_set_bms(&bms);
    rpi_vesc_test_ui_tick();
    ASSERT_FALSE(g_ui.esc_connected);
    ASSERT_NEAR(64.0f, g_ui.battery_proc, 0.1f);
    ASSERT_NEAR(12.8f, g_ui.amp_hours,    0.05f);

    /* Case D: VESC DISCONNECTED, BMS OFFLINE -> SOC, Ah, Range all NaN */
    ui_sink_clear_bms();
    rpi_vesc_test_ui_tick();
    ASSERT_NAN(g_ui.battery_proc);
    ASSERT_NAN(g_ui.amp_hours);
    ASSERT_NAN(g_ui.range);
}

static void test_direct_mode_ignores_live_bms(void)
{
    reset_env();
    set_both_mode_and_cap(BATTERY_CALC_MODE_DIRECT, 20.0f);

    /* Live JK-BMS is connected, but user selected DIRECT mode -> MUST NOT use BMS! */
    bms_telem_t bms = {0};
    bms.connected    = true;
    bms.fresh        = true;
    bms.soc          = 33.0f;
    bms.remaining_ah = 6.6f;
    bms.full_ah      = 20.0f;
    bms.voltage      = 49.0f;
    ui_sink_set_bms(&bms);

    /* Disconnected VESC in Direct mode: must NOT overwrite battery_proc with BMS 33% */
    rpi_vesc_test_ui_tick();
    ASSERT_NEAR(0.0f, g_ui.battery_proc, 0.01f);

    /* Connected VESC in Direct mode: must use VESC battery_level (82%), not BMS (33%) */
    uint8_t pkt[128];
    int len = build_setup_selective(pkt, 55.0f, 0.82f, 3.0f, 0.0f,
                                    150.0f, 0.0f, 5000.0f, 700.0f, 5.0f, 1000.0f);
    rpi_vesc_feed_packet(pkt, len);
    rpi_vesc_test_ui_tick();
    ASSERT_NEAR(82.0f, g_ui.battery_proc, 0.2f);
    ASSERT_NEAR(16.4f, g_ui.amp_hours,    0.1f);
}

static void test_push_zeros_parity(void)
{
    /* BMS mode offline: push_zeros sets battery_proc=NAN, amp_hours=NAN, range=0 */
    reset_env();
    set_both_mode_and_cap(BATTERY_CALC_MODE_BMS, 20.0f);
    ui_sink_clear_bms();
    rpi_vesc_test_ui_tick();
    ASSERT_NAN(g_ui.battery_proc);
    ASSERT_NAN(g_ui.amp_hours);

    /* Direct mode: push_zeros sets battery_proc=0, range=NAN */
    reset_env();
    set_both_mode_and_cap(BATTERY_CALC_MODE_DIRECT, 20.0f);
    rpi_vesc_test_ui_tick();
    ASSERT_NEAR(0.0f, g_ui.battery_proc, 0.01f);
    ASSERT_NAN(g_ui.range);
}

int main(void)
{
    printf("--- Suite: Battery & Telemetry Parity (ESP32-P4 vs RPi) ---\n");
    RUN_TEST(test_direct_mode_parity);
    RUN_TEST(test_smart_mode_regen_parity);
    RUN_TEST(test_bms_mode_online_and_offline_parity);
    RUN_TEST(test_direct_mode_ignores_live_bms);
    RUN_TEST(test_push_zeros_parity);
    TEST_SUMMARY("test_battery_parity");
}
