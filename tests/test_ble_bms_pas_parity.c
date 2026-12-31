/*
 * BLE Central parser & telemetry parity test:
 * Tests real rpi3a/app/rpi_ble_central.c (JK-BMS 300-byte frames, VESC BLE
 * NUS framing, and BLE PAS cadence freshness/stale semantics) against the
 * ESP32-P4 protocol contract.
 */
#include "test_harness.h"
#include "test_esp_shim.h"

#include "bms_battery.h"
#include "ble_cadence_client.h"
#include "vesc_can/crc.h"
#include "vesc_can/packet_parser.h"
#include "rpi_vesc.h"

#include <math.h>
#include <string.h>

/* Test hooks exposed by rpi_ble_central.c under -DRPI_UNIT_TEST */
void rpi_ble_test_reset(void);
void rpi_ble_test_jk_feed(const uint8_t *data, size_t len);
void rpi_ble_test_vesc_feed(const uint8_t *data, size_t len);
void rpi_ble_test_set_pas_sample(bool bound, bool connected, bool subscribed,
                                 int16_t centi_rpm, uint32_t rx_ms);

/* Capture packets forwarded by vesc_ble_feed_bytes -> rpi_vesc_feed_packet */
static uint8_t s_vesc_pkt[512];
static int     s_vesc_pkt_len = 0;
static int     s_vesc_pkt_cnt = 0;

void rpi_vesc_feed_packet(const uint8_t *payload, int len)
{
    s_vesc_pkt_cnt++;
    s_vesc_pkt_len = len;
    if (payload && len > 0 && (size_t)len <= sizeof(s_vesc_pkt)) {
        memcpy(s_vesc_pkt, payload, (size_t)len);
    }
}

static void wr_u16_le(uint8_t *d, int off, uint16_t v)
{
    d[off]     = (uint8_t)(v & 0xFF);
    d[off + 1] = (uint8_t)(v >> 8);
}

static void wr_u32_le(uint8_t *d, int off, uint32_t v)
{
    d[off]     = (uint8_t)(v & 0xFF);
    d[off + 1] = (uint8_t)((v >> 8) & 0xFF);
    d[off + 2] = (uint8_t)((v >> 16) & 0xFF);
    d[off + 3] = (uint8_t)((v >> 24) & 0xFF);
}

static void wr_i32_le(uint8_t *d, int off, int32_t v)
{
    wr_u32_le(d, off, (uint32_t)v);
}

static void wr_i16_le(uint8_t *d, int off, int16_t v)
{
    wr_u16_le(d, off, (uint16_t)v);
}

static void finalize_jk_frame(uint8_t f[300])
{
    f[0] = 0x55; f[1] = 0xAA; f[2] = 0xEB; f[3] = 0x90;
    uint32_t sum = 0;
    for (int i = 0; i < 299; i++) sum += f[i];
    f[299] = (uint8_t)(sum & 0xFF);
}

static void test_jk_bms_24s_cell_frame_and_chunked_rx(void)
{
    test_clock_set_ms(10000);
    rpi_ble_test_reset();

    uint8_t f[300];
    memset(f, 0, sizeof(f));
    f[4] = 0x02; /* JK_TYPE_CELL */

    /* 16S pack: 3.700V..3.715V (min cell 1 = 3.700, max cell 16 = 3.715, delta = 0.015V) */
    uint32_t mask = 0;
    for (int i = 0; i < 16; i++) {
        wr_u16_le(f, 6 + i * 2, (uint16_t)(3700 + i));
        mask |= (1U << i);
    }
    wr_u32_le(f, 54, mask);      /* 24S cell enabled bitmask */
    wr_u16_le(f, 58, 3707);      /* avg mV */
    wr_u16_le(f, 60, 15);        /* delta mV */

    /* 24S offsets (o = 0) */
    wr_u32_le(f, 118, 59320);    /* 59.320 V */
    wr_i32_le(f, 126, -15500);   /* -15.500 A */
    wr_i16_le(f, 130, 265);      /* T1 = 26.5 C */
    wr_i16_le(f, 132, 270);      /* T2 = 27.0 C */
    wr_i16_le(f, 134, 315);      /* TMOS = 31.5 C */
    f[140] = 1;                  /* balancing */
    f[141] = 78;                 /* SOC = 78% */
    wr_u32_le(f, 142, 15600);    /* remaining = 15.600 Ah */
    wr_u32_le(f, 146, 20000);    /* full = 20.000 Ah */
    wr_u32_le(f, 150, 42);       /* cycles = 42 */
    f[158] = 99;                 /* SOH = 99% */
    f[166] = 1;                  /* charge MOS */
    f[167] = 1;                  /* discharge MOS */
    f[183] = 0;                  /* heating */
    finalize_jk_frame(f);

    /* Feed leading garbage + frame split into 20-byte BLE MTU chunks */
    const uint8_t junk[5] = { 0x11, 0x22, 0x55, 0x00, 0xFF };
    rpi_ble_test_jk_feed(junk, sizeof(junk));
    for (size_t off = 0; off < 300; off += 20) {
        size_t chunk = (300 - off > 20) ? 20 : (300 - off);
        rpi_ble_test_jk_feed(f + off, chunk);
    }

    bms_telem_t out;
    bms_battery_get(&out);
    ASSERT_TRUE(out.has_data);
    ASSERT_TRUE(out.fresh);
    ASSERT_EQ_INT(16, out.cell_count);
    ASSERT_NEAR(78.0f,   out.soc,          0.01f);
    ASSERT_NEAR(15.6f,   out.remaining_ah, 0.01f);
    ASSERT_NEAR(20.0f,   out.full_ah,      0.01f);
    ASSERT_NEAR(59.32f,  out.voltage,      0.01f);
    ASSERT_NEAR(-15.5f,  out.current,      0.01f);
    ASSERT_NEAR(26.5f,   out.temp1,        0.1f);
    ASSERT_NEAR(27.0f,   out.temp2,        0.1f);
    ASSERT_NEAR(31.5f,   out.temp_mos,     0.1f);
    ASSERT_NEAR(3.700f,  out.cell_min,     0.001f);
    ASSERT_NEAR(3.715f,  out.cell_max,     0.001f);
    ASSERT_NEAR(0.015f,  out.cell_delta,   0.001f);
    ASSERT_EQ_INT(1,     out.cell_min_index);
    ASSERT_EQ_INT(16,    out.cell_max_index);
    ASSERT_EQ_U32(42,    out.cycles);
    ASSERT_NEAR(99.0f,   out.soh,          0.1f);
    ASSERT_TRUE(out.balancing);
    ASSERT_TRUE(out.charging_mos);
    ASSERT_TRUE(out.discharging_mos);
    ASSERT_FALSE(out.heating);

    /* Corrupt checksum frame must be ignored and not clobber live telemetry */
    f[141] = 10; /* tamper SOC without updating checksum */
    rpi_ble_test_jk_feed(f, 300);
    bms_battery_get(&out);
    ASSERT_NEAR(78.0f, out.soc, 0.01f);

    /* Stale after >15s without new frame */
    test_clock_advance_ms(16000);
    bms_battery_get(&out);
    ASSERT_FALSE(out.fresh);
}

static void test_jk_bms_devinfo_model_parsing(void)
{
    test_clock_set_ms(10000);
    rpi_ble_test_reset();

    uint8_t f[300];
    memset(f, 0, sizeof(f));
    f[4] = 0x03; /* JK_TYPE_DEVINFO */
    memcpy(f + 6, "JK-B2A24S20P", 12);
    finalize_jk_frame(f);

    rpi_ble_test_jk_feed(f, 300);

    bms_telem_t out;
    bms_battery_get(&out);
    ASSERT_STR_EQ("JK-B2A24S20P", out.model);
}

static void test_vesc_ble_framing_and_bad_crc(void)
{
    test_clock_set_ms(10000);
    rpi_ble_test_reset();
    s_vesc_pkt_cnt = 0;

    uint8_t payload[12] = { 4, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
    uint8_t frame[32];
    uint16_t flen = packet_build_frame(payload, sizeof(payload), frame, sizeof(frame));
    ASSERT_TRUE(flen > 0);

    /* Feed in 2 pieces */
    rpi_ble_test_vesc_feed(frame, 5);
    ASSERT_EQ_INT(0, s_vesc_pkt_cnt);
    rpi_ble_test_vesc_feed(frame + 5, flen - 5);
    ASSERT_EQ_INT(1, s_vesc_pkt_cnt);
    ASSERT_EQ_INT(12, s_vesc_pkt_len);
    ASSERT_MEM_EQ(payload, s_vesc_pkt, 12);

    /* Corrupt CRC must be rejected */
    frame[flen - 2] ^= 0x55;
    s_vesc_pkt_cnt = 0;
    rpi_ble_test_vesc_feed(frame, flen);
    ASSERT_EQ_INT(0, s_vesc_pkt_cnt);
}

static void test_ble_pas_cadence_state_and_age(void)
{
    test_clock_set_ms(50000);
    rpi_ble_test_reset();

    rpi_ble_test_set_pas_sample(true, true, true, 7250 /* 72.50 RPM */, 50000);
    ble_cadence_state_t st;
    ble_cadence_get(&st);
    ASSERT_TRUE(st.bound);
    ASSERT_TRUE(st.connected);
    ASSERT_EQ_INT(7250, st.centi_rpm);
    ASSERT_EQ_U32(0, st.age_ms);

    test_clock_advance_ms(1200);
    ble_cadence_get(&st);
    ASSERT_EQ_U32(1200, st.age_ms);

    /* After forget, must reset bound & centi_rpm */
    ble_cadence_forget();
    ble_cadence_get(&st);
    ASSERT_FALSE(st.bound);
    ASSERT_EQ_INT(0, st.centi_rpm);
}

int main(void)
{
    printf("--- Suite: BLE Central (JK-BMS / VESC BLE / PAS) Parity ---\n");
    RUN_TEST(test_jk_bms_24s_cell_frame_and_chunked_rx);
    RUN_TEST(test_jk_bms_devinfo_model_parsing);
    RUN_TEST(test_vesc_ble_framing_and_bad_crc);
    RUN_TEST(test_ble_pas_cadence_state_and_age);
    TEST_SUMMARY("test_ble_bms_pas_parity");
}
