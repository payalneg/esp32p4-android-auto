#define _DEFAULT_SOURCE
#include "rpi_vesc.h"
#include "rpi_tick.h"
#include "custom.h"
#include "bms_battery.h"
#include "dashboard_theme.h"
#include "settings_wrapper.h"
#include "vesc_can/buffer.h"
#include "vesc_can/crc.h"
#include "vesc_odo_persist.h"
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

#define COMM_GET_VALUES 4

/* VESC CAN extended IDs */
#define CAN_PACKET_FILL_RX_BUFFER        5
#define CAN_PACKET_FILL_RX_BUFFER_LONG   6
#define CAN_PACKET_PROCESS_RX_BUFFER     7
#define CAN_PACKET_PROCESS_SHORT_BUFFER  8
#define CAN_PACKET_STATUS                9
#define CAN_PACKET_STATUS_2              14
#define CAN_PACKET_STATUS_3              15
#define CAN_PACKET_STATUS_4              16
#define CAN_PACKET_STATUS_5              27

extern void rpi_ble_gatt_notify_nus_tx(const uint8_t *data, size_t len);

static int s_can_sock_shared = -1;
static int s_usb_fd_shared   = -1;
static uint8_t s_can_rx_reasm[2048];
static uint8_t s_nus_rx_buf[2048];
static size_t  s_nus_rx_len = 0;

typedef struct {
    float    temp_fet;
    float    temp_motor;
    float    current_motor;
    float    current_in;
    float    duty;
    float    erpm;
    float    v_in;
    float    amp_hours;
    float    watt_hours;
    int32_t  tach_abs;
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

static void parse_comm_get_values(const uint8_t *data, int len);

void rpi_vesc_feed_packet(const uint8_t *payload, int len)
{
    if (!payload || len <= 0) return;
    if (payload[0] == COMM_GET_VALUES) {
        parse_comm_get_values(payload, len);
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
    ind += 4; /* ah_charged */
    float wh         = buffer_get_float32(data, 10000.0f, &ind);
    ind += 4; /* wh_charged */
    ind += 4; /* tach */
    int32_t tach_abs = buffer_get_int32(data, &ind);
    uint8_t fault    = data[ind++];

    pthread_mutex_lock(&s_lock);
    s_state.temp_fet      = temp_fet;
    s_state.temp_motor    = temp_motor;
    s_state.current_motor = curr_motor;
    s_state.current_in    = curr_in;
    s_state.duty          = duty;
    s_state.erpm          = erpm;
    s_state.v_in          = v_in;
    s_state.amp_hours     = ah;
    s_state.watt_hours    = wh;
    s_state.tach_abs      = tach_abs;
    s_state.fault         = fault;
    s_state.last_rx_ms    = rpi_tick_ms();
    s_state.valid         = true;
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

        uint8_t req = COMM_GET_VALUES;
        send_vesc_packet(fd, &req, 1);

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
                            parse_comm_get_values(rx + hdr, (int)plen);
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

static void *can_thread(void *arg)
{
    (void)arg;
    const char *ifname = getenv("VESC_CAN_IF");
    if (!ifname || !*ifname) ifname = "can0";

    int sock = -1;
    while (s_running) {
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

        struct timeval tv = { .tv_sec = 0, .tv_usec = 200000 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sock, &rfds);
        int r = select(sock + 1, &rfds, NULL, NULL, &tv);
        if (r <= 0) continue;

        struct can_frame cf;
        ssize_t n = read(sock, &cf, sizeof(cf));
        if (n < (ssize_t)sizeof(cf)) {
            s_can_sock_shared = -1;
            close(sock);
            sock = -1;
            continue;
        }
        if (!(cf.can_id & CAN_EFF_FLAG)) continue;

        uint32_t eid = cf.can_id & CAN_EFF_MASK;
        uint8_t  node_id = (uint8_t)(eid & 0xFF);
        uint8_t  pkt_id  = (uint8_t)((eid >> 8) & 0xFF);
        uint8_t  my_id   = settings_wrapper_get_controller_id();

        /* Reassemble VESC CAN responses addressed to our display controller_id -> BLE NUS TX */
        if (node_id == my_id &&
            (pkt_id == CAN_PACKET_FILL_RX_BUFFER || pkt_id == CAN_PACKET_FILL_RX_BUFFER_LONG ||
             pkt_id == CAN_PACKET_PROCESS_RX_BUFFER || pkt_id == CAN_PACKET_PROCESS_SHORT_BUFFER)) {
            if (pkt_id == CAN_PACKET_FILL_RX_BUFFER && cf.can_dlc >= 2) {
                size_t ofs = cf.data[0];
                size_t cnt = (size_t)cf.can_dlc - 1U;
                if (ofs + cnt <= sizeof(s_can_rx_reasm)) {
                    memcpy(s_can_rx_reasm + ofs, cf.data + 1, cnt);
                }
            } else if (pkt_id == CAN_PACKET_FILL_RX_BUFFER_LONG && cf.can_dlc >= 3) {
                size_t ofs = ((size_t)cf.data[0] << 8) | cf.data[1];
                size_t cnt = (size_t)cf.can_dlc - 2U;
                if (ofs + cnt <= sizeof(s_can_rx_reasm)) {
                    memcpy(s_can_rx_reasm + ofs, cf.data + 2, cnt);
                }
            } else if (pkt_id == CAN_PACKET_PROCESS_RX_BUFFER && cf.can_dlc >= 6) {
                uint16_t plen = ((uint16_t)cf.data[2] << 8) | cf.data[3];
                uint16_t rcrc = ((uint16_t)cf.data[4] << 8) | cf.data[5];
                if (plen > 0 && plen <= sizeof(s_can_rx_reasm) && crc16(s_can_rx_reasm, plen) == rcrc) {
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
            } else if (pkt_id == CAN_PACKET_PROCESS_SHORT_BUFFER && cf.can_dlc >= 3) {
                size_t plen = (size_t)cf.can_dlc - 2U;
                uint16_t c = crc16(cf.data + 2, (uint32_t)plen);
                uint8_t pkt[16];
                pkt[0] = 2; pkt[1] = (uint8_t)plen;
                memcpy(pkt + 2, cf.data + 2, plen);
                pkt[2 + plen] = (uint8_t)(c >> 8);
                pkt[3 + plen] = (uint8_t)(c & 0xFF);
                pkt[4 + plen] = 3;
                rpi_ble_gatt_notify_nus_tx(pkt, plen + 5U);
            }
            continue;
        }

        uint8_t  target  = settings_wrapper_get_target_vesc_id();
        if (target != 255 && node_id != target) continue;

        int32_t ind = 0;
        pthread_mutex_lock(&s_lock);
        switch (pkt_id) {
        case CAN_PACKET_STATUS:
            if (cf.can_dlc >= 8) {
                s_state.erpm          = (float)buffer_get_int32(cf.data, &ind);
                s_state.current_motor = buffer_get_float16(cf.data, 10.0f, &ind);
                s_state.duty          = buffer_get_float16(cf.data, 1000.0f, &ind);
                s_state.last_rx_ms    = rpi_tick_ms();
                s_state.valid         = true;
            }
            break;
        case CAN_PACKET_STATUS_2:
            if (cf.can_dlc >= 4) {
                s_state.amp_hours = buffer_get_float32(cf.data, 10000.0f, &ind);
                s_state.last_rx_ms = rpi_tick_ms();
            }
            break;
        case CAN_PACKET_STATUS_3:
            if (cf.can_dlc >= 4) {
                s_state.watt_hours = buffer_get_float32(cf.data, 10000.0f, &ind);
                s_state.last_rx_ms = rpi_tick_ms();
            }
            break;
        case CAN_PACKET_STATUS_4:
            if (cf.can_dlc >= 6) {
                s_state.temp_fet   = buffer_get_float16(cf.data, 10.0f, &ind);
                s_state.temp_motor = buffer_get_float16(cf.data, 10.0f, &ind);
                s_state.current_in = buffer_get_float16(cf.data, 10.0f, &ind);
                s_state.last_rx_ms = rpi_tick_ms();
            }
            break;
        case CAN_PACKET_STATUS_5:
            if (cf.can_dlc >= 6) {
                s_state.tach_abs = buffer_get_int32(cf.data, &ind);
                s_state.v_in     = buffer_get_float16(cf.data, 10.0f, &ind);
                s_state.last_rx_ms = rpi_tick_ms();
            }
            break;
        default:
            break;
        }
        pthread_mutex_unlock(&s_lock);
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
    ssize_t wr = write(sock, &cf, sizeof(cf));
    (void)wr;
}

static void forward_vesc_payload_to_can(const uint8_t *payload, size_t plen)
{
    int sock = s_can_sock_shared;
    if (sock < 0 || plen == 0) return;

    uint8_t target = settings_wrapper_get_target_vesc_id();
    if (target == 255) target = 0;
    uint8_t my_id = settings_wrapper_get_controller_id();

    if (plen <= 6) {
        uint8_t buf[8];
        buf[0] = my_id;
        buf[1] = 0; /* commands_send: send response back */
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
            send_can_frame_raw(sock, ((uint32_t)CAN_PACKET_FILL_RX_BUFFER << 8) | target,
                               buf, (uint8_t)(chunk + 1U));
            off += chunk;
        } else {
            size_t chunk = plen - off;
            if (chunk > 6) chunk = 6;
            buf[0] = (uint8_t)(off >> 8);
            buf[1] = (uint8_t)(off & 0xFF);
            memcpy(buf + 2, payload + off, chunk);
            send_can_frame_raw(sock, ((uint32_t)CAN_PACKET_FILL_RX_BUFFER_LONG << 8) | target,
                               buf, (uint8_t)(chunk + 2U));
            off += chunk;
        }
    }

    uint16_t c = crc16(payload, (uint32_t)plen);
    uint8_t proc[6] = {
        my_id, 0,
        (uint8_t)(plen >> 8), (uint8_t)(plen & 0xFF),
        (uint8_t)(c >> 8), (uint8_t)(c & 0xFF)
    };
    send_can_frame_raw(sock, ((uint32_t)CAN_PACKET_PROCESS_RX_BUFFER << 8) | target, proc, 6);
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
                forward_vesc_payload_to_can(s_nus_rx_buf + hdr_len, plen);
            }
        }
        memmove(s_nus_rx_buf, s_nus_rx_buf + total, s_nus_rx_len - total);
        s_nus_rx_len -= total;
    }
}

void rpi_vesc_apply_can_bitrate(uint8_t speed_index)
{
    static const unsigned long rates[] = { 125000UL, 250000UL, 500000UL, 1000000UL };
    unsigned long bps = (speed_index < 4) ? rates[speed_index] : 500000UL;
    if (access("/sys/class/net/can0", F_OK) != 0) return;
    char cmd[128];
    snprintf(cmd, sizeof(cmd),
             "ip link set can0 down 2>/dev/null; ip link set can0 type can bitrate %lu 2>/dev/null; ip link set can0 up 2>/dev/null",
             bps);
    int rc = system(cmd);
    fprintf(stderr, "rpi_vesc: applied can0 bitrate %lu bps (rc=%d)\n", bps, rc);
}

static bool s_zeros_pushed = false;

static void push_zeros_locked(void)
{
    int bmode = (int)settings_wrapper_get_battery_calc_mode();
    update_speed(0.0f);
    update_current(0.0f);
    update_battery_proc(bmode == 2 /* BMS */ ? NAN : 0.0f);
    update_trip(0.0f);
    update_range(bmode == BATTERY_CALC_MODE_DIRECT ? NAN : 0.0f);
    update_temp_fet(0.0f);
    update_temp_motor(0.0f);
    update_amp_hours(0.0f);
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

    /* FPS */
    s_fps_frames++;
    if (now - s_fps_last_ms >= 1000U) {
        s_last_fps = (int)(s_fps_frames * 1000U / (now - s_fps_last_ms));
        s_fps_frames = 0;
        s_fps_last_ms = now;
        update_fps(s_last_fps);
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

    bool connected = st.valid && ((now - st.last_rx_ms) < 2000U);
    update_esc_connection_status(connected);
    update_odometer(odo_persist_get_km());
    hide_mode_text();
    update_cruise_control_status(false);

    if (!connected) {
        /* When Battery Calculation == BMS (2), show live JK-BMS SOC/Ah/Voltage even with ESC offline */
        if ((int)settings_wrapper_get_battery_calc_mode() == 2) {
            bms_telem_t bms;
            bms_battery_get(&bms);
            if (bms.fresh) {
                update_battery_proc(bms.soc);
                update_amp_hours(bms.remaining_ah);
                update_battery_voltage(bms.voltage);
            } else {
                update_battery_proc(NAN);
                update_range(NAN);
            }
        }
        return;
    }

    float speed_kmh = fabsf(settings_wrapper_calculate_speed_kmh(st.erpm));
    update_speed(speed_kmh);
    update_current(st.current_in);
    update_motor_current(st.current_motor);
    update_battery_voltage(st.v_in);
    update_temp_fet(st.temp_fet);
    update_temp_motor(st.temp_motor);
    update_amp_hours(st.amp_hours);
    update_uptime(now);

    float cap = settings_wrapper_get_battery_capacity();
    if (cap > 0.1f) {
        float soc = ((cap - st.amp_hours) / cap) * 100.0f;
        if (soc < 0.0f) soc = 0.0f;
        if (soc > 100.0f) soc = 100.0f;
        update_battery_proc(soc);
    }
}

void rpi_vesc_start(void)
{
    if (s_running) return;
    s_running = true;
    s_fps_last_ms = rpi_tick_ms();

    if (pthread_create(&s_usb_tid, NULL, usb_thread, NULL) == 0) {
        s_usb_started = true;
    }
    if (pthread_create(&s_can_tid, NULL, can_thread, NULL) == 0) {
        s_can_started = true;
    }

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
}

bool rpi_vesc_is_connected(void)
{
    pthread_mutex_lock(&s_lock);
    bool ok = s_state.valid && ((rpi_tick_ms() - s_state.last_rx_ms) < 2000U);
    pthread_mutex_unlock(&s_lock);
    return ok;
}

void rpi_vesc_get_hud(float *speed_kmh, int *batt_pct, bool *batt_valid, bool *cc_active)
{
    rpi_vesc_state_t st;
    pthread_mutex_lock(&s_lock);
    st = s_state;
    pthread_mutex_unlock(&s_lock);

    bool ok = st.valid && ((rpi_tick_ms() - st.last_rx_ms) < 2000U);
    if (speed_kmh) *speed_kmh = ok ? fabsf(settings_wrapper_calculate_speed_kmh(st.erpm)) : 0.0f;
    if (cc_active) *cc_active = false;
    if (batt_valid) *batt_valid = false;
    if (batt_pct) *batt_pct = 0;

    if (ok) {
        float cap = settings_wrapper_get_battery_capacity();
        if (cap > 0.1f) {
            float soc = ((cap - st.amp_hours) / cap) * 100.0f;
            if (soc < 0.0f) soc = 0.0f;
            if (soc > 100.0f) soc = 100.0f;
            if (batt_pct) *batt_pct = (int)(soc + 0.5f);
            if (batt_valid) *batt_valid = true;
        }
    }
}

void rpi_vesc_get_battery_pack(int *soc_pct, float *volts, float *rem_ah, bool *valid)
{
    rpi_vesc_state_t st;
    pthread_mutex_lock(&s_lock);
    st = s_state;
    pthread_mutex_unlock(&s_lock);

    bool ok = st.valid && ((rpi_tick_ms() - st.last_rx_ms) < 2000U);
    if (valid) *valid = ok;
    if (volts) *volts = ok ? st.v_in : 0.0f;
    float cap = settings_wrapper_get_battery_capacity();
    float rem = (ok && cap > 0.1f) ? (cap - st.amp_hours) : 0.0f;
    if (rem < 0.0f) rem = 0.0f;
    if (rem_ah) *rem_ah = rem;
    if (soc_pct) {
        if (ok && cap > 0.1f) {
            float soc = (rem / cap) * 100.0f;
            if (soc > 100.0f) soc = 100.0f;
            *soc_pct = (int)(soc + 0.5f);
        } else {
            *soc_pct = -1;
        }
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
