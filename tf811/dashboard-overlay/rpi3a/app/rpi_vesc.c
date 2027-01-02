#define _DEFAULT_SOURCE
#include "rpi_vesc.h"
#include "pal_capabilities.h"
#include "rpi_fbdev.h"
#include "rpi_tick.h"
#include "custom.h"
#include "bms_battery.h"
#include "dashboard_theme.h"
#include "settings_wrapper.h"
#include "speed_sensor.h"
#include "vesc_can/buffer.h"
#include "vesc_can/can_scan.h"
#include "vesc_can/comm_can.h"
#include "vesc_can/crc.h"
#include "vesc_can/vesc_io_data.h"
#include "vesc_can/vesc_lisp_code.h"
#include "vesc_can/vesc_lisp_panel.h"
#include "vesc_odo_persist.h"

extern bool vct_busy(void);
extern bool vesc_config_transport_process_response(const uint8_t *d, unsigned int l);
#include "lvgl/lvgl.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/can.h>
#include <linux/can/raw.h>
#include <math.h>
#include <net/if.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

#define COMM_GET_VALUES                 4
#define COMM_GET_DECODED_PPM            31
#define COMM_GET_DECODED_ADC            32
#define COMM_CUSTOM_APP_DATA            36
#define COMM_GET_VALUES_SETUP           47
#define COMM_GET_VALUES_SELECTIVE       50
#define COMM_GET_VALUES_SETUP_SELECTIVE 51

/* Matches components/vesc_can/vesc_rt_data.c */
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
#define MASK_TACHOMETER         (1U << 13)
#define MASK_TACHOMETER_ABS     (1U << 14)
#define MASK_POSITION           (1U << 15)
#define MASK_FAULT_CODE         (1U << 16)
#define MASK_VESC_ID            (1U << 17)
#define MASK_NUM_VESCS          (1U << 18)
#define MASK_BATTERY_WH         (1U << 19)
#define MASK_ODOMETER           (1U << 20)
#define MASK_UPTIME_MS          (1U << 21)

#define RANGE_FIELDS (MASK_WATT_HOURS | MASK_WATT_HOURS_CHARGED | MASK_TACHOMETER_ABS | MASK_BATTERY_WH)
#define RPI_VESC_FRESH_MS 5000U
#define RPI_RANGE_MAX_KM  999.9f

/* VESC CAN extended IDs */
#define CAN_PACKET_FILL_RX_BUFFER        5
#define CAN_PACKET_FILL_RX_BUFFER_LONG   6
#define CAN_PACKET_PROCESS_RX_BUFFER     7
#define CAN_PACKET_PROCESS_SHORT_BUFFER  8
#define CAN_PACKET_STATUS                9
#define CAN_PACKET_STATUS_2              14
#define CAN_PACKET_STATUS_3              15
#define CAN_PACKET_STATUS_4              16
#define CAN_PACKET_PING                  17
#define CAN_PACKET_PONG                  18
#define CAN_PACKET_STATUS_5              27

static volatile bool s_can_scan_active = false;
static void send_can_frame_raw(int sock, uint32_t eid, const uint8_t *data, uint8_t dlc);

extern void rpi_ble_gatt_notify_nus_tx(const uint8_t *data, size_t len);

static int s_can_sock_shared = -1;
static int s_usb_fd_shared   = -1;
static uint8_t s_can_rx_reasm[2048];
static volatile bool     s_can_req_in_flight = false;
static volatile uint32_t s_can_req_sent_ms   = 0;
static volatile uint32_t s_nus_last_rx_ms    = 0;
static uint8_t s_nus_rx_buf[2048];
static size_t  s_nus_rx_len = 0;

typedef struct {
    float    temp_fet;
    float    temp_motor;
    float    current_motor;
    float    current_in;
    float    duty;
    float    erpm;
    float    speed_ms;
    bool     has_speed;
    float    v_in;
    float    battery_level;
    bool     has_battery_level;
    float    amp_hours;
    float    amp_hours_charged;
    float    watt_hours;
    float    watt_hours_charged;
    float    battery_wh;
    float    tach_abs_m;
    int32_t  tach_abs;
    uint32_t odometer_m;
    uint32_t uptime_ms;
    bool     has_uptime;
    float    direct_range_km;
    uint8_t  fault;
    uint32_t last_rx_ms;
    bool     valid;
} rpi_vesc_state_t;

static pthread_mutex_t  s_lock = PTHREAD_MUTEX_INITIALIZER;
static rpi_vesc_state_t s_state;
static volatile bool    s_running = false;
static pthread_t        s_usb_tid;
static pthread_t        s_can_tid;
static bool             s_usb_started = false;
static bool             s_can_started = false;

static uint32_t s_fps_frames = 0;
static uint32_t s_fps_last_ms = 0;
static int      s_last_fps = 0;

static int open_serial_vesc(const char *path)
{
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;

    struct termios tio;
    if (tcgetattr(fd, &tio) != 0) {
        close(fd);
        return -1;
    }
    cfmakeraw(&tio);
    cfsetispeed(&tio, B115200);
    cfsetospeed(&tio, B115200);
    tio.c_cflag |= (CLOCAL | CREAD);
    tio.c_cc[VMIN]  = 0;
    tio.c_cc[VTIME] = 0;
    if (tcsetattr(fd, TCSANOW, &tio) != 0) {
        close(fd);
        return -1;
    }
    tcflush(fd, TCIOFLUSH);
    fprintf(stderr, "rpi_vesc: opened USB serial %s\n", path);
    return fd;
}

static int probe_usb_vesc(void)
{
    const char *env = getenv("VESC_DEV");
    if (env && *env) {
        return open_serial_vesc(env);
    }
    static const char *const cands[] = {
        "/dev/ttyACM0", "/dev/ttyACM1", "/dev/ttyUSB0", "/dev/ttyUSB1"
    };
    for (size_t i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
        int fd = open_serial_vesc(cands[i]);
        if (fd >= 0) return fd;
    }
    return -1;
}

static void send_vesc_packet(int fd, const uint8_t *payload, uint16_t len)
{
    uint8_t frame[264];
    size_t pos = 0;
    if (len <= 255) {
        frame[pos++] = 2;
        frame[pos++] = (uint8_t)len;
    } else {
        return;
    }
    memcpy(frame + pos, payload, len);
    pos += len;
    uint16_t c = crc16(payload, len);
    frame[pos++] = (uint8_t)(c >> 8);
    frame[pos++] = (uint8_t)(c & 0xFF);
    frame[pos++] = 3;
    ssize_t wr = write(fd, frame, pos);
    (void)wr;
}

static float calc_direct_range_km(float left_wh, float used_wh, float regen_wh, float distance_m)
{
    if (!isfinite(left_wh) || left_wh < 0.0f ||
        !isfinite(used_wh) || used_wh < 0.0f ||
        !isfinite(regen_wh) || regen_wh < 0.0f ||
        !isfinite(distance_m) || distance_m < 100.0f || used_wh <= regen_wh) {
        return NAN;
    }
    return fminf(left_wh * (distance_m / 1000.0f) / (used_wh - regen_wh), RPI_RANGE_MAX_KM);
}

static void parse_comm_get_values(const uint8_t *data, int len);
static void parse_comm_get_values_setup(const uint8_t *data, int len);

void rpi_vesc_feed_packet(const uint8_t *payload, int len)
{
    if (!payload || len <= 0) return;
    if (vesc_config_transport_process_response(payload, (unsigned int)len)) {
        return;
    }
    if (vesc_lisp_code_busy()) {
        vesc_lisp_code_process_response(payload, (unsigned int)len);
    }
    if (payload[0] == COMM_GET_VALUES) {
        parse_comm_get_values(payload, len);
    } else if (payload[0] == COMM_GET_VALUES_SETUP ||
               payload[0] == COMM_GET_VALUES_SELECTIVE ||
               payload[0] == COMM_GET_VALUES_SETUP_SELECTIVE) {
        parse_comm_get_values_setup(payload, len);
    } else if (payload[0] == COMM_GET_DECODED_ADC ||
               payload[0] == COMM_GET_DECODED_PPM) {
        vesc_io_data_process_response(payload, (unsigned int)len);
    } else if (payload[0] == COMM_CUSTOM_APP_DATA) {
        vesc_lisp_panel_process_response(payload, (unsigned int)len);
    }
}

static void parse_comm_get_values(const uint8_t *data, int len)
{
    if (len < 55 || data[0] != COMM_GET_VALUES) return;

    int32_t ind = 1;
    float temp_fet   = buffer_get_float16(data, 10.0f, &ind);
    float temp_motor = buffer_get_float16(data, 10.0f, &ind);
    float curr_motor = buffer_get_float32(data, 100.0f, &ind);
    float curr_in    = buffer_get_float32(data, 100.0f, &ind);
    ind += 8; /* id, iq */
    float duty       = buffer_get_float16(data, 1000.0f, &ind);
    float erpm       = buffer_get_float32(data, 1.0f, &ind);
    float v_in       = buffer_get_float16(data, 10.0f, &ind);
    float ah         = buffer_get_float32(data, 10000.0f, &ind);
    float ah_chg     = buffer_get_float32(data, 10000.0f, &ind);
    float wh         = buffer_get_float32(data, 10000.0f, &ind);
    float wh_chg     = buffer_get_float32(data, 10000.0f, &ind);
    ind += 4; /* tach */
    int32_t tach_abs = buffer_get_int32(data, &ind);
    uint8_t fault    = data[ind++];

    pthread_mutex_lock(&s_lock);
    s_state.temp_fet           = temp_fet;
    s_state.temp_motor         = temp_motor;
    s_state.current_motor      = curr_motor;
    s_state.current_in         = curr_in;
    s_state.duty               = duty;
    s_state.erpm               = erpm;
    s_state.v_in               = v_in;
    s_state.amp_hours          = ah;
    s_state.amp_hours_charged  = ah_chg;
    s_state.watt_hours         = wh;
    s_state.watt_hours_charged = wh_chg;
    s_state.tach_abs           = tach_abs;
    s_state.fault              = fault;
    s_state.last_rx_ms         = rpi_tick_ms();
    s_state.valid              = true;
    pthread_mutex_unlock(&s_lock);
}

static void parse_comm_get_values_setup(const uint8_t *data, int len)
{
    if (len < 1) return;
    uint8_t cmd = data[0];
    int32_t ind = 1;
    uint32_t mask = 0xFFFFFFFFu;
    if (cmd != COMM_GET_VALUES_SETUP) {
        if (len < 5) return;
        mask = buffer_get_uint32(data, &ind);
    }

    pthread_mutex_lock(&s_lock);
    uint32_t range_fields = 0;
    if ((mask & MASK_TEMP_MOS) && ind + 2 <= len)
        s_state.temp_fet = buffer_get_float16(data, 1e1f, &ind);
    if ((mask & MASK_TEMP_MOTOR) && ind + 2 <= len)
        s_state.temp_motor = buffer_get_float16(data, 1e1f, &ind);
    if ((mask & MASK_CURRENT_MOTOR) && ind + 4 <= len)
        s_state.current_motor = buffer_get_float32(data, 1e2f, &ind);
    if ((mask & MASK_CURRENT_IN) && ind + 4 <= len)
        s_state.current_in = buffer_get_float32(data, 1e2f, &ind);
    if ((mask & MASK_DUTY_NOW) && ind + 2 <= len)
        s_state.duty = buffer_get_float16(data, 1e3f, &ind);
    if ((mask & MASK_RPM) && ind + 4 <= len)
        s_state.erpm = buffer_get_float32(data, 1e0f, &ind);
    if ((mask & MASK_SPEED) && ind + 4 <= len) {
        s_state.speed_ms  = buffer_get_float32(data, 1e3f, &ind);
        s_state.has_speed = true;
    }
    if ((mask & MASK_V_IN) && ind + 2 <= len)
        s_state.v_in = buffer_get_float16(data, 1e1f, &ind);
    if ((mask & MASK_BATTERY_LEVEL) && ind + 2 <= len) {
        s_state.battery_level     = buffer_get_float16(data, 1e3f, &ind);
        s_state.has_battery_level = true;
    }
    if ((mask & MASK_AMP_HOURS) && ind + 4 <= len)
        s_state.amp_hours = buffer_get_float32(data, 1e4f, &ind);
    if ((mask & MASK_AMP_HOURS_CHARGED) && ind + 4 <= len)
        s_state.amp_hours_charged = buffer_get_float32(data, 1e4f, &ind);
    if ((mask & MASK_WATT_HOURS) && ind + 4 <= len) {
        s_state.watt_hours = buffer_get_float32(data, 1e4f, &ind);
        range_fields |= MASK_WATT_HOURS;
    }
    if ((mask & MASK_WATT_HOURS_CHARGED) && ind + 4 <= len) {
        s_state.watt_hours_charged = buffer_get_float32(data, 1e4f, &ind);
        range_fields |= MASK_WATT_HOURS_CHARGED;
    }
    if ((mask & MASK_TACHOMETER) && ind + 4 <= len)
        ind += 4;
    if ((mask & MASK_TACHOMETER_ABS) && ind + 4 <= len) {
        s_state.tach_abs_m = buffer_get_float32(data, 1e3f, &ind);
        s_state.tach_abs   = (int32_t)s_state.tach_abs_m;
        range_fields |= MASK_TACHOMETER_ABS;
    }
    if ((mask & MASK_POSITION) && ind + 4 <= len)
        ind += 4;
    if ((mask & MASK_FAULT_CODE) && ind + 1 <= len)
        s_state.fault = data[ind++];
    if ((mask & MASK_VESC_ID) && ind + 1 <= len)
        ind += 1;
    if ((mask & MASK_NUM_VESCS) && ind + 1 <= len)
        ind += 1;
    if ((mask & MASK_BATTERY_WH) && ind + 4 <= len) {
        s_state.battery_wh = buffer_get_float32(data, 1e3f, &ind);
        range_fields |= MASK_BATTERY_WH;
    }
    if ((mask & MASK_ODOMETER) && ind + 4 <= len)
        s_state.odometer_m = buffer_get_uint32(data, &ind);
    if ((mask & MASK_UPTIME_MS) && ind + 4 <= len) {
        s_state.uptime_ms  = buffer_get_uint32(data, &ind);
        s_state.has_uptime = true;
    }

    if (cmd != COMM_GET_VALUES_SELECTIVE && range_fields == RANGE_FIELDS) {
        s_state.direct_range_km = calc_direct_range_km(
            s_state.battery_wh, s_state.watt_hours,
            s_state.watt_hours_charged, s_state.tach_abs_m);
    }

    s_state.last_rx_ms = rpi_tick_ms();
    s_state.valid      = true;
    pthread_mutex_unlock(&s_lock);
}

static void *usb_thread(void *arg)
{
    (void)arg;
    int fd = -1;
    uint8_t rx[512];
    size_t rx_len = 0;

    while (s_running) {
        if (fd < 0) {
            fd = probe_usb_vesc();
            if (fd < 0) {
                usleep(1000000);
                continue;
            }
            rx_len = 0;
        }

        uint32_t mask =
            MASK_AMP_HOURS | MASK_AMP_HOURS_CHARGED |
            MASK_TEMP_MOS | MASK_TEMP_MOTOR |
            MASK_CURRENT_MOTOR | MASK_CURRENT_IN |
            MASK_DUTY_NOW | MASK_RPM |
            MASK_BATTERY_LEVEL | MASK_SPEED | MASK_V_IN |
            MASK_WATT_HOURS | MASK_WATT_HOURS_CHARGED |
            MASK_TACHOMETER_ABS | MASK_FAULT_CODE |
            MASK_BATTERY_WH | MASK_ODOMETER | MASK_UPTIME_MS;
        if (!vct_busy() && !vesc_lisp_code_busy()) {
            uint8_t req[5];
            int32_t rind = 0;
            req[rind++] = COMM_GET_VALUES_SETUP_SELECTIVE;
            buffer_append_uint32(req, mask, &rind);
            send_vesc_packet(fd, req, (uint16_t)rind);

            static uint32_t s_usb_vlp_ms = 0;
            uint32_t now_usb = rpi_tick_ms();
            if (now_usb - s_usb_vlp_ms >= 200U) {
                s_usb_vlp_ms = now_usb;
                vesc_lisp_panel_dash_loop();
                vesc_lisp_panel_poll_loop();
                if (vesc_io_data_is_active()) {
                    vesc_io_data_loop();
                }
            }
        }

        struct timeval tv = { .tv_sec = 0, .tv_usec = 50000 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        int r = select(fd + 1, &rfds, NULL, NULL, &tv);
        if (r > 0 && FD_ISSET(fd, &rfds)) {
            ssize_t n = read(fd, rx + rx_len, sizeof(rx) - rx_len);
            if (n <= 0) {
                if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
                    fprintf(stderr, "rpi_vesc: USB serial closed\n");
                    close(fd);
                    fd = -1;
                    continue;
                }
            } else {
                rx_len += (size_t)n;
                /* Scan for framed VESC packets */
                while (rx_len >= 6) {
                    if (rx[0] != 2 && rx[0] != 3) {
                        memmove(rx, rx + 1, --rx_len);
                        continue;
                    }
                    size_t hdr = (rx[0] == 2) ? 2 : 3;
                    if (rx_len < hdr) break;
                    size_t plen = (rx[0] == 2) ? rx[1] : (((size_t)rx[1] << 8) | rx[2]);
                    size_t total = hdr + plen + 3;
                    if (plen == 0 || total > sizeof(rx)) {
                        memmove(rx, rx + 1, --rx_len);
                        continue;
                    }
                    if (rx_len < total) break;
                    if (rx[total - 1] == 3) {
                        uint16_t got_crc = ((uint16_t)rx[hdr + plen] << 8) | rx[hdr + plen + 1];
                        if (crc16(rx + hdr, (unsigned int)plen) == got_crc) {
                            rpi_vesc_feed_packet(rx + hdr, (int)plen);
                        }
                    }
                    memmove(rx, rx + total, rx_len - total);
                    rx_len -= total;
                }
            }
        }
    }

    if (fd >= 0) close(fd);
    return NULL;
}

static pthread_mutex_t s_can_log_lock = PTHREAD_MUTEX_INITIALIZER;
static can_frame_t     s_can_log[CAN_FRAME_LOG_SIZE];
static size_t          s_can_log_head = 0;
static size_t          s_can_log_count = 0;
static uint32_t        s_can_rx_frames = 0;
static uint32_t        s_can_tx_frames = 0;
static uint32_t        s_can_tx_err_streak = 0;

static void can_log_push(uint32_t eid, const uint8_t *data, uint8_t dlc, bool tx)
{
    pthread_mutex_lock(&s_can_log_lock);
    can_frame_t *e = &s_can_log[s_can_log_head];
    e->ms   = rpi_tick_ms();
    e->id   = eid;
    e->dlc  = dlc > 8 ? 8 : dlc;
    e->tx   = tx;
    e->extd = true;
    e->rtr  = false;
    if (data && e->dlc > 0) memcpy(e->data, data, e->dlc);
    if (e->dlc < 8) memset(e->data + e->dlc, 0, 8 - e->dlc);
    s_can_log_head = (s_can_log_head + 1) % CAN_FRAME_LOG_SIZE;
    if (s_can_log_count < CAN_FRAME_LOG_SIZE) s_can_log_count++;
    if (tx) s_can_tx_frames++;
    else    s_can_rx_frames++;
    pthread_mutex_unlock(&s_can_log_lock);
}

static void process_can_frame(const struct can_frame *cf)
{
    if (!cf || !(cf->can_id & CAN_EFF_FLAG)) return;

    uint32_t eid = cf->can_id & CAN_EFF_MASK;
    can_log_push(eid, cf->data, cf->can_dlc, false);
    uint8_t  node_id = (uint8_t)(eid & 0xFF);
    uint8_t  pkt_id  = (uint8_t)((eid >> 8) & 0xFF);
    uint8_t  my_id   = settings_wrapper_get_controller_id();

    /* Reassemble VESC CAN responses addressed to our display controller_id -> BLE NUS TX */
    if (node_id == my_id &&
        (pkt_id == CAN_PACKET_FILL_RX_BUFFER || pkt_id == CAN_PACKET_FILL_RX_BUFFER_LONG ||
         pkt_id == CAN_PACKET_PROCESS_RX_BUFFER || pkt_id == CAN_PACKET_PROCESS_SHORT_BUFFER)) {
        if (pkt_id == CAN_PACKET_FILL_RX_BUFFER && cf->can_dlc >= 2) {
            size_t ofs = cf->data[0];
            size_t cnt = (size_t)cf->can_dlc - 1U;
            if (ofs + cnt <= sizeof(s_can_rx_reasm)) {
                memcpy(s_can_rx_reasm + ofs, cf->data + 1, cnt);
            }
        } else if (pkt_id == CAN_PACKET_FILL_RX_BUFFER_LONG && cf->can_dlc >= 3) {
            size_t ofs = ((size_t)cf->data[0] << 8) | cf->data[1];
            size_t cnt = (size_t)cf->can_dlc - 2U;
            if (ofs + cnt <= sizeof(s_can_rx_reasm)) {
                memcpy(s_can_rx_reasm + ofs, cf->data + 2, cnt);
            }
        } else if (pkt_id == CAN_PACKET_PROCESS_RX_BUFFER && cf->can_dlc >= 6) {
            uint16_t plen = ((uint16_t)cf->data[2] << 8) | cf->data[3];
            uint16_t rcrc = ((uint16_t)cf->data[4] << 8) | cf->data[5];
            if (plen > 0 && plen <= sizeof(s_can_rx_reasm) && crc16(s_can_rx_reasm, plen) == rcrc) {
                s_can_req_in_flight = false;
                /* Feed local dashboard telemetry / config / LISP / IO */
                rpi_vesc_feed_packet(s_can_rx_reasm, (int)plen);

                uint8_t pkt[2056];
                size_t pos = 0;
                if (plen <= 255) { pkt[pos++] = 2; pkt[pos++] = (uint8_t)plen; }
                else { pkt[pos++] = 3; pkt[pos++] = (uint8_t)(plen >> 8); pkt[pos++] = (uint8_t)(plen & 0xFF); }
                memcpy(pkt + pos, s_can_rx_reasm, plen);
                pos += plen;
                pkt[pos++] = (uint8_t)(rcrc >> 8);
                pkt[pos++] = (uint8_t)(rcrc & 0xFF);
                pkt[pos++] = 3;
                rpi_ble_gatt_notify_nus_tx(pkt, pos);
            }
        } else if (pkt_id == CAN_PACKET_PROCESS_SHORT_BUFFER && cf->can_dlc >= 3) {
            size_t plen = (size_t)cf->can_dlc - 2U;
            s_can_req_in_flight = false;
            /* Short replies (SET_MCCONF/APPCONF ACK, LISP_WRITE/ERASE/SET_RUNNING ACK, etc.) */
            rpi_vesc_feed_packet(cf->data + 2, (int)plen);

            uint16_t c = crc16(cf->data + 2, (uint32_t)plen);
            uint8_t pkt[16];
            pkt[0] = 2; pkt[1] = (uint8_t)plen;
            memcpy(pkt + 2, cf->data + 2, plen);
            pkt[2 + plen] = (uint8_t)(c >> 8);
            pkt[3 + plen] = (uint8_t)(c & 0xFF);
            pkt[4 + plen] = 3;
            rpi_ble_gatt_notify_nus_tx(pkt, plen + 5U);
        }
        return;
    }

    uint8_t  target  = settings_wrapper_get_target_vesc_id();
    if (target != 255 && node_id != target) return;

    int32_t ind = 0;
    pthread_mutex_lock(&s_lock);
    switch (pkt_id) {
    case CAN_PACKET_STATUS:
        if (cf->can_dlc >= 8) {
            s_state.erpm          = (float)buffer_get_int32(cf->data, &ind);
            s_state.current_motor = buffer_get_float16(cf->data, 10.0f, &ind);
            s_state.duty          = buffer_get_float16(cf->data, 1000.0f, &ind);
            s_state.last_rx_ms    = rpi_tick_ms();
            s_state.valid         = true;
        }
        break;
    case CAN_PACKET_STATUS_2:
        if (cf->can_dlc >= 4) {
            s_state.amp_hours = buffer_get_float32(cf->data, 10000.0f, &ind);
            if (cf->can_dlc >= 8) {
                s_state.amp_hours_charged = buffer_get_float32(cf->data, 10000.0f, &ind);
            }
            s_state.last_rx_ms = rpi_tick_ms();
        }
        break;
    case CAN_PACKET_STATUS_3:
        if (cf->can_dlc >= 4) {
            s_state.watt_hours = buffer_get_float32(cf->data, 10000.0f, &ind);
            if (cf->can_dlc >= 8) {
                s_state.watt_hours_charged = buffer_get_float32(cf->data, 10000.0f, &ind);
            }
            s_state.last_rx_ms = rpi_tick_ms();
        }
        break;
    case CAN_PACKET_STATUS_4:
        if (cf->can_dlc >= 6) {
            s_state.temp_fet   = buffer_get_float16(cf->data, 10.0f, &ind);
            s_state.temp_motor = buffer_get_float16(cf->data, 10.0f, &ind);
            s_state.current_in = buffer_get_float16(cf->data, 10.0f, &ind);
            s_state.last_rx_ms = rpi_tick_ms();
        }
        break;
    case CAN_PACKET_STATUS_5:
        if (cf->can_dlc >= 6) {
            s_state.tach_abs = buffer_get_int32(cf->data, &ind);
            s_state.v_in     = buffer_get_float16(cf->data, 10.0f, &ind);
            s_state.last_rx_ms = rpi_tick_ms();
        }
        break;
    default:
        break;
    }
    pthread_mutex_unlock(&s_lock);
}

static void *can_thread(void *arg)
{
    (void)arg;
    const char *ifname = getenv("VESC_CAN_IF");
    if (!ifname || !*ifname) ifname = "can0";

    int sock = -1;
    uint32_t last_poll_ms = 0;
    uint32_t last_vlp_ms  = 0;
    uint32_t last_rx_seen = 0;
    uint32_t last_rx_change_ms = rpi_tick_ms();
    uint32_t last_reset_ms = 0;
    bool     had_rx = false;
    while (s_running) {
        if (s_can_scan_active) {
            if (sock >= 0) {
                s_can_sock_shared = -1;
                close(sock);
                sock = -1;
            }
            usleep(50000);
            continue;
        }
        if (sock < 0) {
            int s = socket(PF_CAN, SOCK_RAW, CAN_RAW);
            if (s < 0) {
                usleep(2000000);
                continue;
            }
            struct ifreq ifr;
            memset(&ifr, 0, sizeof(ifr));
            snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
            if (ioctl(s, SIOCGIFINDEX, &ifr) < 0) {
                close(s);
                usleep(2000000);
                continue;
            }
            struct sockaddr_can addr;
            memset(&addr, 0, sizeof(addr));
            addr.can_family  = AF_CAN;
            addr.can_ifindex = ifr.ifr_ifindex;
            if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
                close(s);
                usleep(2000000);
                continue;
            }
            sock = s;
            s_can_sock_shared = s;
            fprintf(stderr, "rpi_vesc: bound SocketCAN %s\n", ifname);
        }

        /* Watchdog for mcp251x bus-off / stuck IRQ: if TX returns ENOBUFS/ENETDOWN
         * repeatedly or RX stalls for 3.5s after VESC was previously alive, reset can0. */
        uint32_t now_ms = rpi_tick_ms();
        uint32_t cur_rx;
        pthread_mutex_lock(&s_can_log_lock);
        cur_rx = s_can_rx_frames;
        pthread_mutex_unlock(&s_can_log_lock);
        if (cur_rx != last_rx_seen) {
            last_rx_seen = cur_rx;
            last_rx_change_ms = now_ms;
            had_rx = true;
            s_can_tx_err_streak = 0;
        }
        bool nus_active = (s_nus_last_rx_ms != 0 && (now_ms - s_nus_last_rx_ms) < 500U);
        bool can_polling_active = !vct_busy() && !vesc_lisp_code_busy() && !nus_active &&
                                  !settings_wrapper_get_vesc_link_ble() && s_usb_fd_shared < 0;
        bool tx_broken = (s_can_tx_err_streak >= 4U);
        bool rx_stalled = (had_rx && can_polling_active && (now_ms - last_rx_change_ms) >= 3500U);
        if ((tx_broken || rx_stalled) && (last_reset_ms == 0 || (now_ms - last_reset_ms) >= 6000U)) {
            fprintf(stderr, "rpi_vesc: CAN %s (tx_err=%u) — resetting %s\n",
                    tx_broken ? "TX error/bus-off" : "RX stall",
                    (unsigned)s_can_tx_err_streak, ifname);
            s_can_sock_shared = -1;
            close(sock);
            sock = -1;
            s_can_tx_err_streak = 0;
            s_can_req_in_flight = false;
            last_reset_ms = now_ms ? now_ms : 1;
            last_rx_change_ms = now_ms;
            rpi_vesc_apply_can_bitrate(settings_wrapper_get_can_speed_index());
            continue;
        }

        /* Strictly serialised CAN polling (one request in flight at a time, matching ESP32-P4
         * comm_can_send_buffer_sync) so multi-frame replies never collide in s_can_rx_reasm[].
         * Runs at ~15-17 Hz (65 ms cadence) as soon as each reply lands; 120 ms timeout on drop. */
        if (s_can_req_in_flight && (now_ms - s_can_req_sent_ms) >= 120U) {
            s_can_req_in_flight = false;
        }
        static uint8_t s_aux_slot = 0;
        if (!s_can_req_in_flight && can_polling_active) {
            if ((now_ms - last_poll_ms) >= 65U) {
                last_poll_ms = now_ms;
                uint8_t target = settings_wrapper_get_target_vesc_id();
                uint8_t my_id  = settings_wrapper_get_controller_id();
                if (target != 255) {
                    uint32_t mask =
                        MASK_AMP_HOURS | MASK_AMP_HOURS_CHARGED |
                        MASK_TEMP_MOS | MASK_TEMP_MOTOR |
                        MASK_CURRENT_MOTOR | MASK_CURRENT_IN |
                        MASK_DUTY_NOW | MASK_RPM |
                        MASK_BATTERY_LEVEL | MASK_SPEED | MASK_V_IN |
                        MASK_WATT_HOURS | MASK_WATT_HOURS_CHARGED |
                        MASK_TACHOMETER_ABS | MASK_FAULT_CODE |
                        MASK_BATTERY_WH | MASK_ODOMETER | MASK_UPTIME_MS;
                    uint8_t req[7];
                    int32_t ind = 0;
                    req[ind++] = my_id;
                    req[ind++] = 0;
                    req[ind++] = COMM_GET_VALUES_SETUP_SELECTIVE;
                    buffer_append_uint32(req, mask, &ind);
                    s_can_req_in_flight = true;
                    s_can_req_sent_ms   = now_ms;
                    send_can_frame_raw(sock, ((uint32_t)CAN_PACKET_PROCESS_SHORT_BUFFER << 8) | target,
                                       req, (uint8_t)ind);
                }
            } else if ((now_ms - last_vlp_ms) >= 120U) {
                last_vlp_ms = now_ms;
                uint8_t slot = s_aux_slot++ % 4;
                if (slot == 0) {
                    s_can_req_in_flight = true;
                    s_can_req_sent_ms   = now_ms;
                    vesc_lisp_panel_dash_loop();
                } else if (slot == 1) {
                    vesc_lisp_panel_poll_loop();
                } else if (slot == 2 && vesc_io_data_is_active()) {
                    uint8_t cmd = COMM_GET_DECODED_ADC;
                    s_can_req_in_flight = true;
                    s_can_req_sent_ms   = now_ms;
                    rpi_vesc_send_payload(&cmd, 1, false);
                } else if (slot == 3 && vesc_io_data_is_active()) {
                    uint8_t cmd = COMM_GET_DECODED_PPM;
                    s_can_req_in_flight = true;
                    s_can_req_sent_ms   = now_ms;
                    rpi_vesc_send_payload(&cmd, 1, false);
                }
            }
        }

        struct timeval tv = { .tv_sec = 0, .tv_usec = 10000 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sock, &rfds);
        int r = select(sock + 1, &rfds, NULL, NULL, &tv);
        if (r <= 0) continue;

        /* Drain all queued CAN frames in one burst so reassembly completes immediately */
        for (int burst = 0; burst < 32; burst++) {
            struct can_frame cf;
            ssize_t n = recv(sock, &cf, sizeof(cf), MSG_DONTWAIT);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                s_can_sock_shared = -1;
                close(sock);
                sock = -1;
                break;
            }
            if (n < (ssize_t)sizeof(cf)) {
                s_can_sock_shared = -1;
                close(sock);
                sock = -1;
                break;
            }
            process_can_frame(&cf);
        }
    }

    if (sock >= 0) {
        s_can_sock_shared = -1;
        close(sock);
    }
    return NULL;
}

static void send_can_frame_raw(int sock, uint32_t eid, const uint8_t *data, uint8_t dlc)
{
    if (sock < 0 || dlc > 8) return;
    struct can_frame cf;
    memset(&cf, 0, sizeof(cf));
    cf.can_id  = CAN_EFF_FLAG | (eid & CAN_EFF_MASK);
    cf.can_dlc = dlc;
    memcpy(cf.data, data, dlc);
    ssize_t wr = send(sock, &cf, sizeof(cf), MSG_DONTWAIT);
    if (wr == (ssize_t)sizeof(cf)) {
        s_can_tx_err_streak = 0;
        can_log_push(eid & CAN_EFF_MASK, data, dlc, true);
    } else if (wr < 0 && (errno == ENOBUFS || errno == ENETDOWN || errno == ENXIO || errno == ENODEV)) {
        if (s_can_tx_err_streak < 100U) s_can_tx_err_streak++;
    }
}

static bool send_can_frame_paced(int sock, uint32_t eid, const uint8_t *data, uint8_t dlc)
{
    if (sock < 0 || dlc > 8) return false;
    struct can_frame cf;
    memset(&cf, 0, sizeof(cf));
    cf.can_id  = CAN_EFF_FLAG | (eid & CAN_EFF_MASK);
    cf.can_dlc = dlc;
    memcpy(cf.data, data, dlc);

    /* Multi-frame VESC packets (LISP upload, MCCONF/APPCONF write) exceed can0's
     * txqueuelen (10 frames on mcp251x). Pace frames and retry ENOBUFS/EAGAIN so
     * no FILL_RX_BUFFER frames are silently dropped. */
    for (int attempt = 0; attempt < 60; attempt++) {
        ssize_t wr = send(sock, &cf, sizeof(cf), MSG_DONTWAIT);
        if (wr == (ssize_t)sizeof(cf)) {
            s_can_tx_err_streak = 0;
            can_log_push(eid & CAN_EFF_MASK, data, dlc, true);
            usleep(400);
            return true;
        }
        if (wr < 0 && (errno == ENOBUFS || errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            usleep(1000);
            continue;
        }
        break;
    }
    if (s_can_tx_err_streak < 100U) s_can_tx_err_streak++;
    return false;
}

static void forward_vesc_payload_to_can_ex(uint8_t target, const uint8_t *payload, size_t plen, uint8_t send_mode)
{
    int sock = s_can_sock_shared;
    if (sock < 0 || plen == 0) return;

    if (target == 255) target = 0;
    uint8_t my_id = settings_wrapper_get_controller_id();

    if (plen <= 6) {
        uint8_t buf[8];
        buf[0] = my_id;
        buf[1] = send_mode;
        memcpy(buf + 2, payload, plen);
        send_can_frame_raw(sock, ((uint32_t)CAN_PACKET_PROCESS_SHORT_BUFFER << 8) | target,
                           buf, (uint8_t)(plen + 2U));
        return;
    }

    size_t off = 0;
    while (off < plen) {
        uint8_t buf[8];
        if (off <= 255) {
            size_t chunk = plen - off;
            if (chunk > 7) chunk = 7;
            buf[0] = (uint8_t)off;
            memcpy(buf + 1, payload + off, chunk);
            if (!send_can_frame_paced(sock, ((uint32_t)CAN_PACKET_FILL_RX_BUFFER << 8) | target,
                                      buf, (uint8_t)(chunk + 1U))) {
                return;
            }
            off += chunk;
        } else {
            size_t chunk = plen - off;
            if (chunk > 6) chunk = 6;
            buf[0] = (uint8_t)(off >> 8);
            buf[1] = (uint8_t)(off & 0xFF);
            memcpy(buf + 2, payload + off, chunk);
            if (!send_can_frame_paced(sock, ((uint32_t)CAN_PACKET_FILL_RX_BUFFER_LONG << 8) | target,
                                      buf, (uint8_t)(chunk + 2U))) {
                return;
            }
            off += chunk;
        }
    }

    uint16_t c = crc16(payload, (uint32_t)plen);
    uint8_t proc[6] = {
        my_id, send_mode,
        (uint8_t)(plen >> 8), (uint8_t)(plen & 0xFF),
        (uint8_t)(c >> 8), (uint8_t)(c & 0xFF)
    };
    send_can_frame_paced(sock, ((uint32_t)CAN_PACKET_PROCESS_RX_BUFFER << 8) | target, proc, 6);
}

static void forward_vesc_payload_to_can(const uint8_t *payload, size_t plen)
{
    forward_vesc_payload_to_can_ex(settings_wrapper_get_target_vesc_id(), payload, plen, 0);
}

void rpi_vesc_send_payload_to(uint8_t target_id, const uint8_t *payload, size_t len, bool no_reply)
{
    if (!payload || len == 0) return;
    if (pal_has_cap(PAL_CAP_VESC_USB) && s_usb_fd_shared >= 0) {
        send_vesc_packet(s_usb_fd_shared, payload, (uint16_t)len);
        return;
    }
    if (settings_wrapper_get_vesc_link_ble()) {
        extern bool rpi_ble_vesc_send_payload(uint8_t target_id, const uint8_t *payload, size_t len);
        if (rpi_ble_vesc_send_payload(target_id, payload, len)) return;
    }
    if (pal_has_cap(PAL_CAP_CAN) && s_can_sock_shared >= 0) {
        forward_vesc_payload_to_can_ex(target_id, payload, len, no_reply ? 3 : 0);
    }
}

void rpi_vesc_send_payload(const uint8_t *payload, size_t len, bool no_reply)
{
    rpi_vesc_send_payload_to(settings_wrapper_get_target_vesc_id(), payload, len, no_reply);
}

/* ---------------- Real CAN stats & frame log (replaces simulator stubs) ---------------- */

bool comm_can_is_running(void)
{
    if (!pal_has_cap(PAL_CAP_CAN)) return false;
    return access("/sys/class/net/can0", F_OK) == 0;
}

bool comm_can_get_stats(can_bus_stats_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof *out);
    out->running       = comm_can_is_running();
    out->state         = out->running ? 1 : 0;
    out->controller_id = settings_wrapper_get_controller_id();
    static const uint16_t k_kbps[] = { 125, 250, 500, 1000 };
    uint8_t idx = settings_wrapper_get_can_speed_index();
    out->speed_kbps    = (idx < 4) ? k_kbps[idx] : 500;
    pthread_mutex_lock(&s_can_log_lock);
    out->rx_frames     = s_can_rx_frames;
    out->tx_frames     = s_can_tx_frames;
    pthread_mutex_unlock(&s_can_log_lock);
    return out->running;
}

size_t comm_can_log_read(can_frame_t *out, size_t max)
{
    if (!out || max == 0) return 0;
    pthread_mutex_lock(&s_can_log_lock);
    size_t n = s_can_log_count;
    if (n > max) n = max;
    size_t start = (s_can_log_head + CAN_FRAME_LOG_SIZE - n) % CAN_FRAME_LOG_SIZE;
    for (size_t i = 0; i < n; i++) {
        out[i] = s_can_log[(start + i) % CAN_FRAME_LOG_SIZE];
    }
    pthread_mutex_unlock(&s_can_log_lock);
    return n;
}

void rpi_vesc_nus_rx(const uint8_t *data, size_t len)
{
    if (!data || len == 0) return;

    /* If USB serial VESC is active, forward raw bytes directly */
    if (s_usb_fd_shared >= 0) {
        ssize_t wr = write(s_usb_fd_shared, data, len);
        (void)wr;
        return;
    }

    /* Otherwise frame VESC UART packet and forward over SocketCAN */
    if (s_nus_rx_len + len > sizeof(s_nus_rx_buf)) {
        s_nus_rx_len = 0;
    }
    if (len > sizeof(s_nus_rx_buf)) return;
    memcpy(s_nus_rx_buf + s_nus_rx_len, data, len);
    s_nus_rx_len += len;

    while (s_nus_rx_len >= 5) {
        size_t hdr_len = 0, plen = 0;
        if (s_nus_rx_buf[0] == 2) {
            hdr_len = 2;
            plen = s_nus_rx_buf[1];
        } else if (s_nus_rx_buf[0] == 3) {
            hdr_len = 3;
            plen = ((size_t)s_nus_rx_buf[1] << 8) | s_nus_rx_buf[2];
        } else {
            memmove(s_nus_rx_buf, s_nus_rx_buf + 1, --s_nus_rx_len);
            continue;
        }
        size_t total = hdr_len + plen + 3U;
        if (total > sizeof(s_nus_rx_buf)) {
            s_nus_rx_len = 0;
            break;
        }
        if (s_nus_rx_len < total) break;
        if (s_nus_rx_buf[total - 1] == 3) {
            uint16_t rcrc = ((uint16_t)s_nus_rx_buf[hdr_len + plen] << 8) |
                             s_nus_rx_buf[hdr_len + plen + 1];
            if (crc16(s_nus_rx_buf + hdr_len, (uint32_t)plen) == rcrc) {
                s_nus_last_rx_ms = rpi_tick_ms();
                forward_vesc_payload_to_can(s_nus_rx_buf + hdr_len, plen);
            }
        }
        memmove(s_nus_rx_buf, s_nus_rx_buf + total, s_nus_rx_len - total);
        s_nus_rx_len -= total;
    }
}

static bool set_can0_bitrate_bps(unsigned long bps)
{
    if (access("/sys/class/net/can0", F_OK) != 0) return false;
    char cmd[192];
    snprintf(cmd, sizeof(cmd),
             "ip link set can0 down 2>/dev/null; ip link set can0 type can bitrate %lu restart-ms 100 2>/dev/null && ip link set can0 up 2>/dev/null",
             bps);
    int rc = system(cmd);
    return (rc == 0);
}

void rpi_vesc_apply_can_bitrate(uint8_t speed_index)
{
    if (!pal_has_cap(PAL_CAP_CAN)) return;
    static const unsigned long rates[] = { 125000UL, 250000UL, 500000UL, 1000000UL };
    unsigned long bps = (speed_index < 4) ? rates[speed_index] : 500000UL;
    if (access("/sys/class/net/can0", F_OK) != 0) return;
    if (!set_can0_bitrate_bps(bps)) {
        fprintf(stderr, "rpi_vesc: bitrate %lu bps rejected (8MHz MCP2515?), falling back to 500000\n", bps);
        set_can0_bitrate_bps(500000UL);
    } else {
        fprintf(stderr, "rpi_vesc: applied can0 bitrate %lu bps\n", bps);
    }
}

static bool s_zeros_pushed = false;

/* Unified battery calculation matching ESP32-P4 (vesc_battery_calc.c):
 *  - Mode 2 (BMS):    live JK-BMS SOC & remaining_ah (clamped); NAN when offline/stale.
 *  - Mode 1 (Smart):  net Ah (amp_hours - amp_hours_charged) against configured capacity.
 *  - Mode 0 (Direct): controller battery_level (0..1) * 100 and * capacity. */
static void rpi_display_battery(const rpi_vesc_state_t *st, bool connected,
                                float *out_soc, float *out_rem_ah)
{
    int bmode = (int)settings_wrapper_get_battery_calc_mode();
    float soc = NAN;
    float rem = NAN;

    if (bmode == 2 /* BATTERY_CALC_MODE_BMS */) {
        bms_telem_t bms;
        bms_battery_get(&bms);
        if (bms.connected && bms.fresh && isfinite(bms.soc) &&
            isfinite(bms.full_ah) && bms.full_ah > 0.0f) {
            soc = bms.soc;
            if (soc < 0.0f)   soc = 0.0f;
            if (soc > 100.0f) soc = 100.0f;
            rem = bms.remaining_ah;
            if (rem < 0.0f) rem = 0.0f;
            if (rem > bms.full_ah) rem = bms.full_ah;
        }
    } else if (connected && st) {
        float cap = settings_wrapper_get_battery_capacity();
        if (bmode == 0 /* BATTERY_CALC_MODE_DIRECT */ && st->has_battery_level) {
            soc = st->battery_level * 100.0f;
            if (soc < 0.0f)   soc = 0.0f;
            if (soc > 100.0f) soc = 100.0f;
            rem = (isfinite(cap) && cap > 0.0f && isfinite(st->battery_level))
                      ? (st->battery_level * cap) : NAN;
        } else {
            /* Smart mode (or Direct fallback when only COMM_GET_VALUES/CAN STATUS arrived):
             * integrate net Ah = discharged - regenerated. */
            float net_ah = st->amp_hours - st->amp_hours_charged;
            if (isfinite(cap) && cap > 0.0f) {
                rem = cap - net_ah;
                if (rem < 0.0f) rem = 0.0f;
                if (rem > cap)  rem = cap;
                soc = (rem / cap) * 100.0f;
                if (soc < 0.0f)   soc = 0.0f;
                if (soc > 100.0f) soc = 100.0f;
            } else if (st->has_battery_level) {
                soc = st->battery_level * 100.0f;
            }
        }
    } else {
        /* Disconnected in Direct/Smart: match battery_calc_display_amp_hours(0, 0, 0) */
        soc = 0.0f;
        float cap = settings_wrapper_get_battery_capacity();
        rem = (isfinite(cap) && cap > 0.0f) ? 0.0f : NAN;
    }

    if (out_soc)    *out_soc    = soc;
    if (out_rem_ah) *out_rem_ah = rem;
}

#define RPI_RANGE_UPDATE_DIST_M   100.0f
#define RPI_RANGE_UPDATE_AH       0.05f
#define RPI_RANGE_MIN_INTERVAL_MS 60000U

static float    s_range_last_dist_km = 0.0f;
static float    s_range_last_ah      = 0.0f;
static float    s_range_cached_km    = 0.0f;
static uint32_t s_range_last_ms      = 0;
static bool     s_range_initialized  = false;

static float    s_direct_range_cached = NAN;
static uint32_t s_direct_range_ms     = 0;
static bool     s_direct_range_init   = false;

static float rpi_compute_direct_range_km(const rpi_vesc_state_t *st)
{
    if (!st || !st->valid || !isfinite(st->direct_range_km)) {
        s_direct_range_cached = NAN;
        s_direct_range_init   = false;
        return NAN;
    }
    uint32_t now = rpi_tick_ms();
    if (!s_direct_range_init || (now - s_direct_range_ms) >= RPI_RANGE_MIN_INTERVAL_MS) {
        s_direct_range_cached = st->direct_range_km;
        s_direct_range_ms     = now;
        s_direct_range_init   = true;
    }
    return s_direct_range_cached;
}

static float rpi_compute_smart_range_km(const rpi_vesc_state_t *st, float remaining_ah)
{
    if (!st || !isfinite(remaining_ah)) {
        s_range_cached_km   = NAN;
        s_range_initialized = false;
        return NAN;
    }
    extern float rpi_trip_get_km(void);
    extern float rpi_trip_get_ah(void);
    float dist_km = rpi_trip_get_km();
    float consumed_ah = rpi_trip_get_ah();
    if (!isfinite(dist_km) || !isfinite(consumed_ah)) {
        s_range_cached_km   = NAN;
        s_range_initialized = false;
        return NAN;
    }
    if (dist_km < 0.1f) {
        s_range_cached_km   = 0.0f;
        s_range_initialized = false;
        return 0.0f;
    }

    uint32_t now = rpi_tick_ms();
    float dist_delta_m = (dist_km - s_range_last_dist_km) * 1000.0f;
    float ah_delta     = fabsf(consumed_ah - s_range_last_ah);
    bool moved_enough  = dist_delta_m >= RPI_RANGE_UPDATE_DIST_M ||
                         dist_delta_m < -10.0f ||
                         ah_delta >= RPI_RANGE_UPDATE_AH;
    bool recalc = !s_range_initialized ||
                  (moved_enough && (now - s_range_last_ms) >= RPI_RANGE_MIN_INTERVAL_MS);
    if (recalc) {
        float ah_per_km = consumed_ah / dist_km;
        float est = (ah_per_km < 0.01f) ? RPI_RANGE_MAX_KM : (remaining_ah / ah_per_km);
        if (est > RPI_RANGE_MAX_KM) est = RPI_RANGE_MAX_KM;
        if (est < 0.0f)             est = 0.0f;
        s_range_cached_km    = est;
        s_range_last_dist_km = dist_km;
        s_range_last_ah      = consumed_ah;
        s_range_last_ms      = now;
        s_range_initialized  = true;
    }
    return s_range_cached_km;
}

static void push_zeros_locked(void)
{
    int bmode = (int)settings_wrapper_get_battery_calc_mode();
    float z_soc = 0.0f, z_ah = 0.0f;
    rpi_display_battery(NULL, false, &z_soc, &z_ah);

    update_speed(0.0f);
    update_current(0.0f);
    update_battery_proc(bmode == 2 /* BMS */ ? NAN : 0.0f);
    update_trip(0.0f);
    update_range(bmode == 0 /* DIRECT */ ? NAN : 0.0f);
    update_temp_fet(0.0f);
    update_temp_motor(0.0f);
    update_amp_hours(z_ah);
    update_battery_temp(0.0f);
    update_battery_voltage(0.0f);
    update_odometer(odo_persist_get_km());
    update_fps(0);
    hide_mode_text();
    update_cruise_control_status(false);
}

static void ui_update_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (lv_scr_act() != dashboard_theme_active_screen()) {
        return;
    }

    uint32_t now = rpi_tick_ms();

    /* FPS: count actual flushed display frames from fbdev_flush_cb (not 20 Hz UI timer ticks) */
    if (now - s_fps_last_ms >= 1000U) {
        uint32_t frames = rpi_fbdev_take_frame_count();
        s_last_fps = (int)(frames * 1000U / (now - s_fps_last_ms));
        s_fps_last_ms = now;
        update_fps(s_last_fps);
    }

    /* Phone-pushed BLE wall clock (mirrors main/vesc_ui_updater.c) */
    {
        extern bool notif_bridge_get_phone_time(int *hour, int *minute);
        int clk_h = 0, clk_m = 0;
        if (notif_bridge_get_phone_time(&clk_h, &clk_m)) {
            update_cur_time_hm(clk_h, clk_m);
        } else {
            hide_cur_time();
        }
    }

    if (dashboard_demo_is_active()) {
        s_zeros_pushed = false;
        return;
    }
    if (!s_zeros_pushed) {
        push_zeros_locked();
        s_zeros_pushed = true;
    }

    rpi_vesc_state_t st;
    pthread_mutex_lock(&s_lock);
    st = s_state;
    pthread_mutex_unlock(&s_lock);

    bool connected = st.valid && ((now - st.last_rx_ms) < RPI_VESC_FRESH_MS);
    update_esc_connection_status(connected);

    bool ble_spd = speed_source_is_ble();
    if (ble_spd) {
        update_speed(speed_sensor_get_kmh());
        update_trip(speed_sensor_get_trip_km());
        update_odometer(speed_sensor_get_odometer_km());
    }

    if (connected) {
        odo_persist_update(st.odometer_m);
        extern void rpi_trip_update(float vesc_tach_abs_m, float vesc_net_ah);
        rpi_trip_update(st.tach_abs_m, st.amp_hours - st.amp_hours_charged);
        vlp_dash_t dash;
        if (vesc_lisp_panel_get_dash(&dash)) {
            update_mode_text((uint8_t)dash.current_profile);
            update_cruise_control_status(dash.cruise_active);
            if (dash.cruise_active && dash.rpm_per_ms > 0.1f) {
                update_cruise_speed(dash.cruise_rpm / dash.rpm_per_ms * 3.6f);
            }
        } else {
            hide_mode_text();
            update_cruise_control_status(false);
        }
    } else {
        hide_mode_text();
        update_cruise_control_status(false);
    }
    if (!ble_spd) {
        update_odometer(odo_persist_get_km());
    }

    int bmode = (int)settings_wrapper_get_battery_calc_mode();

    if (!connected) {
        if (bmode == 0 /* DIRECT */) {
            update_range(rpi_compute_direct_range_km(&st));
        } else if (bmode == 2 /* JK-BMS (BLE) */) {
            float soc = NAN, rem_ah = NAN;
            rpi_display_battery(&st, false, &soc, &rem_ah);
            update_battery_proc(soc);
            update_amp_hours(rem_ah);
            if (isfinite(soc)) {
                bms_telem_t bms;
                bms_battery_get(&bms);
                if (bms.voltage > 1.0f) update_battery_voltage(bms.voltage);
                update_range(rpi_compute_smart_range_km(&st, rem_ah));
            } else {
                update_range(NAN);
            }
        }
        return;
    }

    float speed_kmh = st.has_speed ? fabsf(st.speed_ms * 3.6f)
                                   : fabsf(settings_wrapper_calculate_speed_kmh(st.erpm));
    float disp_soc = NAN, disp_ah = NAN;
    rpi_display_battery(&st, true, &disp_soc, &disp_ah);

    if (!ble_spd) update_speed(speed_kmh);
    update_current(st.current_in);
    update_motor_current(st.current_motor);
    update_battery_voltage(st.v_in);
    update_temp_fet(st.temp_fet);
    update_temp_motor(st.temp_motor);
    update_battery_temp(st.temp_fet);
    update_battery_proc(disp_soc);
    update_amp_hours(disp_ah);
    if (!ble_spd) {
        extern float rpi_trip_get_km(void);
        update_trip(rpi_trip_get_km());
    }
    if (bmode == 0 /* DIRECT */) {
        update_range(rpi_compute_direct_range_km(&st));
    } else {
        update_range(rpi_compute_smart_range_km(&st, disp_ah));
    }
    update_uptime(st.has_uptime ? st.uptime_ms : now);
    {
        extern void trip_log_tick(const vesc_setup_values_t *rt);
        vesc_setup_values_t rt;
        rpi_vesc_fill_setup_values(&rt);
        trip_log_tick(&rt);
    }
}

void rpi_vesc_start(void)
{
    if (s_running) return;
    s_running = true;
    s_fps_last_ms = rpi_tick_ms();
    extern void trip_log_init(void);
    trip_log_init();

    if (pal_has_cap(PAL_CAP_VESC_USB) && pthread_create(&s_usb_tid, NULL, usb_thread, NULL) == 0)
        s_usb_started = true;
    if (pal_has_cap(PAL_CAP_CAN) && pthread_create(&s_can_tid, NULL, can_thread, NULL) == 0)
        s_can_started = true;

    lv_timer_create(ui_update_timer_cb, 50, NULL);
}

void rpi_vesc_stop(void)
{
    if (!s_running) return;
    s_running = false;
    if (s_usb_started) {
        pthread_join(s_usb_tid, NULL);
        s_usb_started = false;
    }
    if (s_can_started) {
        pthread_join(s_can_tid, NULL);
        s_can_started = false;
    }
    extern void rpi_trip_log_flush(void);
    rpi_trip_log_flush();
}

bool rpi_vesc_is_connected(void)
{
    pthread_mutex_lock(&s_lock);
    bool ok = s_state.valid && ((rpi_tick_ms() - s_state.last_rx_ms) < RPI_VESC_FRESH_MS);
    pthread_mutex_unlock(&s_lock);
    return ok;
}

void rpi_vesc_get_hud(float *speed_kmh, int *batt_pct, bool *batt_valid, bool *cc_active)
{
    rpi_vesc_state_t st;
    pthread_mutex_lock(&s_lock);
    st = s_state;
    pthread_mutex_unlock(&s_lock);

    bool ok = st.valid && ((rpi_tick_ms() - st.last_rx_ms) < RPI_VESC_FRESH_MS);
    if (speed_kmh) {
        if (speed_source_is_ble()) {
            *speed_kmh = speed_sensor_get_kmh();
        } else {
            *speed_kmh = ok ? (st.has_speed ? fabsf(st.speed_ms * 3.6f)
                                            : fabsf(settings_wrapper_calculate_speed_kmh(st.erpm)))
                            : 0.0f;
        }
    }
    if (cc_active) {
        vlp_dash_t dash;
        *cc_active = (ok && vesc_lisp_panel_get_dash(&dash) && dash.cruise_active);
    }
    if (batt_valid) *batt_valid = false;
    if (batt_pct) *batt_pct = 0;

    int bmode = (int)settings_wrapper_get_battery_calc_mode();
    if (ok || bmode == 2) {
        float soc = NAN, rem = NAN;
        rpi_display_battery(&st, ok, &soc, &rem);
        if (isfinite(soc)) {
            if (batt_pct) *batt_pct = (int)(soc + 0.5f);
            if (batt_valid) *batt_valid = true;
        }
    }
}

void rpi_vesc_fill_setup_values(vesc_setup_values_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));

    rpi_vesc_state_t st;
    pthread_mutex_lock(&s_lock);
    st = s_state;
    pthread_mutex_unlock(&s_lock);

    if (!st.valid) return;

    float speed_kmh = st.has_speed ? fabsf(st.speed_ms * 3.6f)
                                   : fabsf(settings_wrapper_calculate_speed_kmh(st.erpm));
    float disp_soc = NAN, disp_ah = NAN;
    rpi_display_battery(&st, true, &disp_soc, &disp_ah);

    out->temp_mos           = st.temp_fet;
    out->temp_motor         = st.temp_motor;
    out->current_motor      = st.current_motor;
    out->current_in         = st.current_in;
    out->duty_now           = st.duty;
    out->rpm                = st.erpm;
    out->speed              = speed_kmh / 3.6f;
    out->v_in               = st.v_in;
    out->battery_level      = isfinite(disp_soc) ? (disp_soc / 100.0f)
                                                 : (st.has_battery_level ? st.battery_level : 0.0f);
    out->amp_hours          = st.amp_hours;
    out->amp_hours_charged  = st.amp_hours_charged;
    out->watt_hours         = st.watt_hours;
    out->watt_hours_charged = st.watt_hours_charged;
    out->tachometer         = (float)st.tach_abs;
    out->tachometer_abs     = st.tach_abs_m;
    out->fault_code         = st.fault;
    out->vesc_id            = settings_wrapper_get_target_vesc_id();
    out->num_vescs          = 1;
    out->battery_wh         = st.battery_wh;
    out->odometer           = odo_persist_get_m();
    out->uptime_ms          = st.has_uptime ? st.uptime_ms : rpi_tick_ms();
    out->rx_time            = st.last_rx_ms;
}

void rpi_vesc_get_battery_pack(int *soc_pct, float *volts, float *rem_ah, bool *valid)
{
    rpi_vesc_state_t st;
    pthread_mutex_lock(&s_lock);
    st = s_state;
    pthread_mutex_unlock(&s_lock);

    bool ok = st.valid && ((rpi_tick_ms() - st.last_rx_ms) < RPI_VESC_FRESH_MS);
    int bmode = (int)settings_wrapper_get_battery_calc_mode();
    float soc = NAN, rem = NAN;
    if (ok || bmode == 2) {
        rpi_display_battery(&st, ok, &soc, &rem);
    }

    bool have_pack = ok || (bmode == 2 && isfinite(soc));
    if (valid) *valid = have_pack;
    if (volts) {
        if (ok) {
            *volts = st.v_in;
        } else if (bmode == 2 && isfinite(soc)) {
            bms_telem_t bms;
            bms_battery_get(&bms);
            *volts = bms.voltage;
        } else {
            *volts = 0.0f;
        }
    }
    if (rem_ah) *rem_ah = isfinite(rem) ? rem : 0.0f;
    if (soc_pct) {
        *soc_pct = isfinite(soc) ? (int)(soc + 0.5f) : -1;
    }
}

void rpi_vesc_get_can_status(char *out, size_t cap, bool *ok)
{
    if (!out || cap == 0) return;
    if (ok) *ok = false;

    const char *usb_dev = NULL;
    static const char *const k_usb[] = { "/dev/ttyACM0", "/dev/ttyACM1", "/dev/ttyUSB0" };
    for (size_t i = 0; i < sizeof(k_usb) / sizeof(k_usb[0]); i++) {
        if (access(k_usb[i], F_OK) == 0) { usb_dev = k_usb[i]; break; }
    }

    FILE *f = fopen("/sys/class/net/can0/operstate", "r");
    if (!f) {
        if (usb_dev) {
            if (ok) *ok = true;
            snprintf(out, cap, "VESC Bus:\n  CAN: NOT FOUND\n  USB: %s (OK)", usb_dev + 5);
        } else if (access("/sys/bus/spi/devices/spi0.0", F_OK) == 0) {
            snprintf(out, cap, "VESC Bus:\n  CAN: NO CHIP/DRIVER\n  USB: not plugged");
        } else {
            snprintf(out, cap, "VESC Bus:\n  CAN: NOT FOUND\n  USB: not plugged");
        }
        return;
    }
    char st[32] = "unknown";
    if (fgets(st, sizeof(st), f)) {
        size_t l = strlen(st);
        while (l > 0 && (st[l - 1] == '\n' || st[l - 1] == '\r')) st[--l] = '\0';
    }
    fclose(f);

    unsigned long rx = 0, tx = 0;
    FILE *frx = fopen("/sys/class/net/can0/statistics/rx_packets", "r");
    if (frx) { (void)fscanf(frx, "%lu", &rx); fclose(frx); }
    FILE *ftx = fopen("/sys/class/net/can0/statistics/tx_packets", "r");
    if (ftx) { (void)fscanf(ftx, "%lu", &tx); fclose(ftx); }

    bool up = (strcmp(st, "up") == 0 || strcmp(st, "unknown") == 0);
    if (ok) *ok = up || (usb_dev != NULL);
    snprintf(out, cap, "VESC Bus:\n  CAN: %s (%lu/%lu)\n  USB: %s",
             up ? "OK" : st, rx, tx, usb_dev ? (usb_dev + 5) : "not plugged");
}

/* ======================================================================== *
 *  Real SocketCAN Bus Scanner (sweeps 500/250/125/1000 kbps, IDs 1..254)
 * ======================================================================== */
static pthread_mutex_t   s_scan_mtx = PTHREAD_MUTEX_INITIALIZER;
static can_scan_status_t s_scan_st;
static volatile bool     s_scan_stop_req = false;
static uint16_t          s_scan_restore_kbps = 500;
static pthread_t         s_scan_tid;
static bool              s_scan_tid_valid = false;

static const char *scan_hw_label(uint8_t hw_type)
{
    switch (hw_type) {
    case 0: return "VESC";
    case 1: return "VESC BMS";
    case 2: return "Custom module";
    default: return "CAN device";
    }
}

static void scan_record_device(uint8_t id, uint16_t kbps, uint8_t hw_type)
{
    if (id == 0 || id == 255) return;
    pthread_mutex_lock(&s_scan_mtx);
    for (int i = 0; i < s_scan_st.devices; i++) {
        if (s_scan_st.dev[i].id == id && s_scan_st.dev[i].kbps == kbps) {
            pthread_mutex_unlock(&s_scan_mtx);
            return;
        }
    }
    if (s_scan_st.devices < CAN_SCAN_MAX_DEVICES) {
        can_scan_device_t *d = &s_scan_st.dev[s_scan_st.devices++];
        memset(d, 0, sizeof(*d));
        d->id = id;
        d->kbps = kbps;
        d->hw_type = hw_type;
        snprintf(d->name, sizeof(d->name), "%s", scan_hw_label(hw_type));
        fprintf(stderr, "rpi_vesc_scan: found node id=%u (%s) at %u kbps\n",
                (unsigned)id, d->name, (unsigned)kbps);
    }
    pthread_mutex_unlock(&s_scan_mtx);
}

static void scan_drain_rx(int sock, uint16_t kbps, uint8_t my_id, int window_ms)
{
    uint32_t end_ms = rpi_tick_ms() + (uint32_t)window_ms;
    while (!s_scan_stop_req) {
        uint32_t now = rpi_tick_ms();
        if ((int32_t)(end_ms - now) <= 0) break;
        int rem_ms = (int)(end_ms - now);
        if (rem_ms > 20) rem_ms = 20;

        struct timeval tv = { .tv_sec = 0, .tv_usec = rem_ms * 1000 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sock, &rfds);
        int r = select(sock + 1, &rfds, NULL, NULL, &tv);
        if (r <= 0) continue;

        struct can_frame cf;
        ssize_t n = read(sock, &cf, sizeof(cf));
        if (n < (ssize_t)sizeof(cf)) break;
        if (!(cf.can_id & CAN_EFF_FLAG)) continue;

        uint32_t eid = cf.can_id & CAN_EFF_MASK;
        uint8_t node_id = (uint8_t)(eid & 0xFF);
        uint8_t pkt_id  = (uint8_t)((eid >> 8) & 0xFF);

        if (pkt_id == CAN_PACKET_PONG && node_id == my_id && cf.can_dlc >= 1) {
            uint8_t sender = cf.data[0];
            uint8_t hw     = (cf.can_dlc >= 2) ? cf.data[1] : 0;
            if (sender != my_id) scan_record_device(sender, kbps, hw);
        } else if (pkt_id == CAN_PACKET_STATUS || pkt_id == CAN_PACKET_STATUS_2 ||
                   pkt_id == CAN_PACKET_STATUS_3 || pkt_id == CAN_PACKET_STATUS_4 ||
                   pkt_id == CAN_PACKET_STATUS_5) {
            if (node_id != my_id) scan_record_device(node_id, kbps, 0);
        }
    }
}

static void *can_scan_thread(void *arg)
{
    (void)arg;
    const uint16_t speeds[] = { 500, 250, 125, 1000 };
    uint8_t my_id = settings_wrapper_get_controller_id();
    uint16_t restore = s_scan_restore_kbps ? s_scan_restore_kbps : 500;

    s_can_scan_active = true;
    usleep(120000); /* let can_thread close its socket cleanly */

    for (size_t si = 0; si < sizeof(speeds) / sizeof(speeds[0]) && !s_scan_stop_req; si++) {
        uint16_t kbps = speeds[si];
        pthread_mutex_lock(&s_scan_mtx);
        s_scan_st.speed_kbps = kbps;
        s_scan_st.progress = 0;
        pthread_mutex_unlock(&s_scan_mtx);

        if (!set_can0_bitrate_bps((unsigned long)kbps * 1000UL)) {
            fprintf(stderr, "rpi_vesc_scan: skip unsupported bitrate %u kbps\n", (unsigned)kbps);
            continue;
        }
        usleep(40000);

        int sock = socket(PF_CAN, SOCK_RAW, CAN_RAW);
        if (sock < 0) continue;
        struct ifreq ifr;
        memset(&ifr, 0, sizeof(ifr));
        snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "can0");
        if (ioctl(sock, SIOCGIFINDEX, &ifr) < 0) {
            close(sock);
            continue;
        }
        struct sockaddr_can addr;
        memset(&addr, 0, sizeof(addr));
        addr.can_family = AF_CAN;
        addr.can_ifindex = ifr.ifr_ifindex;
        if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
            close(sock);
            continue;
        }

        /* 1. Passive listen 300 ms for periodic VESC CAN_PACKET_STATUS frames */
        scan_drain_rx(sock, kbps, my_id, 300);

        /* 2. Active CAN_PACKET_PING sweep across IDs 1..254 in small bursts */
        for (int id = 1; id <= 254 && !s_scan_stop_req; id++) {
            if (id != my_id) {
                uint8_t ping_data[1] = { my_id };
                send_can_frame_raw(sock, ((uint32_t)CAN_PACKET_PING << 8) | (uint32_t)id,
                                   ping_data, 1);
            }
            if ((id % 16) == 0 || id == 254) {
                scan_drain_rx(sock, kbps, my_id, 45);
                pthread_mutex_lock(&s_scan_mtx);
                s_scan_st.progress = (uint16_t)id;
                pthread_mutex_unlock(&s_scan_mtx);
            }
        }
        close(sock);
    }

    /* Restore configured bitrate (fallback to 500 kbps if rejected by 8 MHz MCP2515) */
    if (!set_can0_bitrate_bps((unsigned long)restore * 1000UL)) {
        set_can0_bitrate_bps(500000UL);
    }

    pthread_mutex_lock(&s_scan_mtx);
    s_scan_st.running = false;
    s_scan_st.done = true;
    s_scan_st.cancelled = s_scan_stop_req;
    pthread_mutex_unlock(&s_scan_mtx);

    s_can_scan_active = false;
    fprintf(stderr, "rpi_vesc_scan: done (devices=%u, cancelled=%d)\n",
            (unsigned)s_scan_st.devices, s_scan_stop_req ? 1 : 0);
    return NULL;
}

bool can_scan_start(uint16_t restore_kbps)
{
    if (!pal_has_cap(PAL_CAP_CAN)) return false;
    if (access("/sys/class/net/can0", F_OK) != 0) return false;
    pthread_mutex_lock(&s_scan_mtx);
    if (s_scan_st.running) {
        pthread_mutex_unlock(&s_scan_mtx);
        return false;
    }
    memset(&s_scan_st, 0, sizeof(s_scan_st));
    s_scan_st.running = true;
    s_scan_st.total_ids = 254;
    s_scan_st.speed_kbps = 500;
    s_scan_stop_req = false;
    s_scan_restore_kbps = restore_kbps ? restore_kbps : 500;
    pthread_mutex_unlock(&s_scan_mtx);

    if (s_scan_tid_valid) {
        pthread_join(s_scan_tid, NULL);
        s_scan_tid_valid = false;
    }
    if (pthread_create(&s_scan_tid, NULL, can_scan_thread, NULL) == 0) {
        s_scan_tid_valid = true;
        return true;
    }
    pthread_mutex_lock(&s_scan_mtx);
    s_scan_st.running = false;
    s_scan_st.done = true;
    pthread_mutex_unlock(&s_scan_mtx);
    return false;
}

void can_scan_stop(void)
{
    s_scan_stop_req = true;
}

void can_scan_stop_wait(void)
{
    s_scan_stop_req = true;
    if (s_scan_tid_valid) {
        pthread_join(s_scan_tid, NULL);
        s_scan_tid_valid = false;
    }
}

bool can_scan_is_running(void)
{
    pthread_mutex_lock(&s_scan_mtx);
    bool r = s_scan_st.running;
    pthread_mutex_unlock(&s_scan_mtx);
    return r;
}

void can_scan_get_status(can_scan_status_t *out)
{
    if (!out) return;
    pthread_mutex_lock(&s_scan_mtx);
    *out = s_scan_st;
    pthread_mutex_unlock(&s_scan_mtx);
}

#ifdef RPI_UNIT_TEST
void rpi_vesc_test_reset(void)
{
    pthread_mutex_lock(&s_lock);
    memset(&s_state, 0, sizeof(s_state));
    s_state.direct_range_km = NAN;
    pthread_mutex_unlock(&s_lock);
    memset(s_can_rx_reasm, 0, sizeof(s_can_rx_reasm));
    memset(s_nus_rx_buf, 0, sizeof(s_nus_rx_buf));
    s_nus_rx_len = 0;
    s_zeros_pushed = false;
    s_fps_frames = 0;
    s_fps_last_ms = rpi_tick_ms();
    s_last_fps = 0;
}

void rpi_vesc_test_ui_tick(void)
{
    ui_update_timer_cb(NULL);
}

void rpi_vesc_test_feed_can_frame(const struct can_frame *cf)
{
    process_can_frame(cf);
}
#endif
