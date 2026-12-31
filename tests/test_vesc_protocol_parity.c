/*
 * Protocol & CAN parity test: ESP32-P4 (vesc_can: packet_parser, vesc_rt_data)
 * vs Raspberry Pi (rpi_vesc.c: COMM_GET_VALUES, SETUP_SELECTIVE, SocketCAN reassembly).
 */
#include "test_harness.h"
#include "test_esp_shim.h"
#include "ui_sink.h"

#include "vesc_can/buffer.h"
#include "vesc_can/crc.h"
#include "vesc_can/packet_parser.h"
#include "vesc_can/vesc_rt_data.h"
#include "settings_wrapper.h"
#include "rpi_vesc.h"

#include <linux/can.h>
#include <math.h>
#include <string.h>

void rpi_vesc_test_reset(void);
void rpi_vesc_test_ui_tick(void);
void rpi_vesc_test_feed_can_frame(const struct can_frame *cf);

/* Stubs required by vesc_rt_data.c */
bool     vesc_link_send_sync(uint8_t id, const uint8_t *d, unsigned int l, uint8_t s, uint32_t t)
{ (void)id; (void)d; (void)l; (void)s; (void)t; return true; }
uint32_t vesc_link_sync_timeout_ms(void) { return 200; }
uint32_t vesc_link_poll_ms(void) { return 100; }
bool     vesc_lisp_poll_active(void) { return false; }
bool     vesc_io_data_is_active(void) { return false; }
bool     vesc_lisp_panel_is_polling(void) { return false; }

static uint8_t  s_parsed_buf[512];
static uint16_t s_parsed_len = 0;
static int      s_parsed_cnt = 0;

static void on_packet(const uint8_t *data, uint16_t len)
{
    s_parsed_cnt++;
    s_parsed_len = len;
    if (len <= sizeof(s_parsed_buf)) memcpy(s_parsed_buf, data, len);
}

static int build_comm_get_values(uint8_t *buf)
{
    int32_t ind = 0;
    buf[ind++] = 4; /* COMM_GET_VALUES */
    buffer_append_float16(buf, 38.2f, 1e1f, &ind);   /* temp_fet */
    buffer_append_float16(buf, 51.7f, 1e1f, &ind);   /* temp_motor */
    buffer_append_float32(buf, 45.50f, 1e2f, &ind);  /* current_motor */
    buffer_append_float32(buf, 18.25f, 1e2f, &ind);  /* current_in */
    buffer_append_float32(buf, 0.0f, 1e2f, &ind);    /* id */
    buffer_append_float32(buf, 0.0f, 1e2f, &ind);    /* iq */
    buffer_append_float16(buf, 0.612f, 1e3f, &ind);  /* duty */
    buffer_append_float32(buf, 4200.0f, 1e0f, &ind); /* erpm */
    buffer_append_float16(buf, 58.4f, 1e1f, &ind);   /* v_in */
    buffer_append_float32(buf, 3.2500f, 1e4f, &ind); /* amp_hours */
    buffer_append_float32(buf, 0.4500f, 1e4f, &ind); /* amp_hours_charged */
    buffer_append_float32(buf, 180.5f, 1e4f, &ind);  /* watt_hours */
    buffer_append_float32(buf, 22.0f, 1e4f, &ind);   /* watt_hours_charged */
    buffer_append_int32(buf, 12345, &ind);           /* tach */
    buffer_append_int32(buf, 67890, &ind);           /* tach_abs */
    buf[ind++] = 0;                                  /* fault */
    buffer_append_float32(buf, 0.0f, 1e6f, &ind);    /* position */
    buf[ind++] = 10;                                 /* vesc_id */
    return (int)ind;
}

static void test_packet_parser_roundtrip_and_errors(void)
{
    uint8_t payload[64];
    for (int i = 0; i < 64; i++) payload[i] = (uint8_t)(i * 3 + 7);

    uint8_t frame[128];
    uint16_t flen = packet_build_frame(payload, sizeof(payload), frame, sizeof(frame));
    ASSERT_TRUE(flen == 1 + 1 + 64 + 2 + 1);

    packet_parser_t p;
    packet_parser_init(&p);
    s_parsed_cnt = 0;
    for (uint16_t i = 0; i < flen; i++) {
        packet_parser_process_byte(&p, frame[i], on_packet);
    }
    ASSERT_EQ_INT(1, s_parsed_cnt);
    ASSERT_EQ_INT(64, s_parsed_len);
    ASSERT_MEM_EQ(payload, s_parsed_buf, 64);

    /* Corrupt CRC must be rejected */
    frame[flen - 2] ^= 0xFF;
    s_parsed_cnt = 0;
    for (uint16_t i = 0; i < flen; i++) {
        packet_parser_process_byte(&p, frame[i], on_packet);
    }
    ASSERT_EQ_INT(0, s_parsed_cnt);

    /* Long packet (>255 bytes) roundtrip */
    uint8_t big[300];
    for (int i = 0; i < 300; i++) big[i] = (uint8_t)(i & 0xFF);
    uint8_t big_frame[320];
    uint16_t blen = packet_build_frame(big, sizeof(big), big_frame, sizeof(big_frame));
    ASSERT_TRUE(blen == 1 + 2 + 300 + 2 + 1);
    s_parsed_cnt = 0;
    for (uint16_t i = 0; i < blen; i++) {
        packet_parser_process_byte(&p, big_frame[i], on_packet);
    }
    ASSERT_EQ_INT(1, s_parsed_cnt);
    ASSERT_EQ_INT(300, s_parsed_len);
    ASSERT_MEM_EQ(big, s_parsed_buf, 300);
}

static void test_comm_get_values_parity(void)
{
    test_clock_set_ms(5000);
    ui_sink_reset();
    vesc_rt_data_init(10, 100);
    rpi_vesc_test_reset();
    settings_wrapper_set_battery_calc_mode(1 /* SMART */);
    settings_wrapper_set_battery_capacity(15.0f);

    uint8_t pkt[128];
    int len = build_comm_get_values(pkt);

    /* Feed identical COMM_GET_VALUES to ESP32-P4 and RPi */
    vesc_rt_data_process_response(pkt, (unsigned int)len);
    rpi_vesc_feed_packet(pkt, len);
    rpi_vesc_test_ui_tick();

    const vesc_setup_values_t *esp = vesc_rt_data_get_latest();
    ASSERT_TRUE(vesc_rt_data_is_fresh());
    ASSERT_TRUE(rpi_vesc_is_connected());

    ASSERT_NEAR(esp->temp_mos,      g_ui.temp_fet,        0.15f);
    ASSERT_NEAR(esp->temp_motor,    g_ui.temp_motor,      0.15f);
    ASSERT_NEAR(esp->current_motor, g_ui.motor_current,   0.05f);
    ASSERT_NEAR(esp->current_in,    g_ui.current,         0.05f);
    ASSERT_NEAR(esp->v_in,          g_ui.battery_voltage, 0.15f);
}

static void test_can_multiframe_reassembly_and_status(void)
{
    test_clock_set_ms(20000);
    ui_sink_reset();
    rpi_vesc_test_reset();
    settings_wrapper_set_controller_id(255);
    settings_wrapper_set_target_vesc_id(10);
    settings_wrapper_set_battery_calc_mode(1 /* SMART */);
    settings_wrapper_set_battery_capacity(15.0f);

    /* Build a COMM_GET_VALUES payload and split into CAN FILL_RX_BUFFER + PROCESS_RX_BUFFER frames */
    uint8_t payload[128];
    int plen = build_comm_get_values(payload);

    int off = 0;
    while (off < plen) {
        struct can_frame cf;
        memset(&cf, 0, sizeof(cf));
        int chunk = plen - off;
        if (chunk > 7) chunk = 7;
        cf.can_id  = CAN_EFF_FLAG | ((5U << 8) | 255U); /* CAN_PACKET_FILL_RX_BUFFER -> my_id=255 */
        cf.can_dlc = (uint8_t)(chunk + 1);
        cf.data[0] = (uint8_t)off;
        memcpy(cf.data + 1, payload + off, (size_t)chunk);
        rpi_vesc_test_feed_can_frame(&cf);
        off += chunk;
    }

    uint16_t c = crc16(payload, (unsigned int)plen);
    struct can_frame proc;
    memset(&proc, 0, sizeof(proc));
    proc.can_id  = CAN_EFF_FLAG | ((7U << 8) | 255U); /* CAN_PACKET_PROCESS_RX_BUFFER -> my_id=255 */
    proc.can_dlc = 6;
    proc.data[0] = 10; /* sender */
    proc.data[1] = 0;
    proc.data[2] = (uint8_t)(plen >> 8);
    proc.data[3] = (uint8_t)(plen & 0xFF);
    proc.data[4] = (uint8_t)(c >> 8);
    proc.data[5] = (uint8_t)(c & 0xFF);
    rpi_vesc_test_feed_can_frame(&proc);

    /* Must have updated local VESC state AND forwarded framed packet over BLE NUS TX */
    ASSERT_TRUE(rpi_vesc_is_connected());
    ASSERT_EQ_INT(1, g_ui.calls_nus_tx);
    ASSERT_TRUE(g_ui.last_nus_tx_len == (size_t)plen + 5U);
    ASSERT_EQ_INT(2, g_ui.last_nus_tx[0]);
    ASSERT_EQ_INT(3, g_ui.last_nus_tx[g_ui.last_nus_tx_len - 1]);

    rpi_vesc_test_ui_tick();
    ASSERT_NEAR(58.4f, g_ui.battery_voltage, 0.15f);
    ASSERT_NEAR(18.25f, g_ui.current, 0.05f);

    /* Passive CAN_PACKET_STATUS_4 & STATUS_5 from target=10 */
    test_clock_advance_ms(500);
    struct can_frame st5;
    memset(&st5, 0, sizeof(st5));
    st5.can_id  = CAN_EFF_FLAG | ((27U << 8) | 10U); /* CAN_PACKET_STATUS_5 */
    st5.can_dlc = 6;
    int32_t ind = 0;
    buffer_append_int32(st5.data, 99999, &ind);
    buffer_append_float16(st5.data, 61.2f, 10.0f, &ind);
    rpi_vesc_test_feed_can_frame(&st5);
    rpi_vesc_test_ui_tick();
    ASSERT_NEAR(61.2f, g_ui.battery_voltage, 0.15f);

    /* Frame from a DIFFERENT node (id=99) must be ignored when target=10 */
    st5.can_id = CAN_EFF_FLAG | ((27U << 8) | 99U);
    ind = 0;
    buffer_append_int32(st5.data, 1, &ind);
    buffer_append_float16(st5.data, 12.3f, 10.0f, &ind);
    rpi_vesc_test_feed_can_frame(&st5);
    rpi_vesc_test_ui_tick();
    ASSERT_NEAR(61.2f, g_ui.battery_voltage, 0.15f);
}

static void test_freshness_window_parity(void)
{
    test_clock_set_ms(10000);
    vesc_rt_data_init(10, 100);
    rpi_vesc_test_reset();

    uint8_t pkt[128];
    int len = build_comm_get_values(pkt);
    vesc_rt_data_process_response(pkt, (unsigned int)len);
    rpi_vesc_feed_packet(pkt, len);

    /* At +3000 ms: ESP32-P4 RT_FRESH_MS is 5000 ms -> both must still be fresh/connected! */
    test_clock_advance_ms(3000);
    ASSERT_TRUE(vesc_rt_data_is_fresh());
    ASSERT_TRUE(rpi_vesc_is_connected());

    /* At +5500 ms total: both must be stale/disconnected */
    test_clock_advance_ms(2500);
    ASSERT_FALSE(vesc_rt_data_is_fresh());
    ASSERT_FALSE(rpi_vesc_is_connected());
}

int main(void)
{
    printf("--- Suite: VESC Protocol & CAN Parity (ESP32-P4 vs RPi) ---\n");
    RUN_TEST(test_packet_parser_roundtrip_and_errors);
    RUN_TEST(test_comm_get_values_parity);
    RUN_TEST(test_can_multiframe_reassembly_and_status);
    RUN_TEST(test_freshness_window_parity);
    TEST_SUMMARY("test_vesc_protocol_parity");
}
