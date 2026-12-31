#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#define _DEFAULT_SOURCE
#include "rpi_aa_bt.h"
#include "rpi_aa_identity.h"
#include "rpi_wifi_sta.h"
#include "rpi_tick.h"
#include "rpi_aa_server.h"
#include <stdatomic.h>

#include <errno.h>
#include <ctype.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef RPI_HAVE_DBUS
#include <dbus/dbus.h>
#endif

/* Linux kernel Bluetooth RFCOMM socket definitions (fallback when built without libdbus). */
#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#ifndef BTPROTO_RFCOMM
#define BTPROTO_RFCOMM 3
#endif

typedef struct {
    uint8_t b[6];
} rpi_bdaddr_t;

struct rpi_sockaddr_rc {
    sa_family_t  rc_family;
    rpi_bdaddr_t rc_bdaddr;
    uint8_t      rc_channel;
};

/* Android Auto Wireless BT RFCOMM + HFP Hands-Free (0x111E, required by Gearhead) */
#define AA_BT_UUID               "4de17a00-52cb-11e6-bdf4-0800200c9a66"
#define AA_BT_PROFILE_PATH       "/com/supervesc/aa_profile"
#define HFP_HF_UUID              "0000111e-0000-1000-8000-00805f9b34fb"
#define HFP_HF_PROFILE_PATH      "/com/supervesc/hfp_hf"
#define AA_BT_AGENT_PATH         "/com/supervesc/bt_agent"
#define AA_BT_RFCOMM_CHANNEL     8
#define HFP_HF_RFCOMM_CHANNEL    7
#define AA_BT_MSG_WIFI_START_REQ 1
#define AA_BT_MSG_WIFI_INFO_REQ  2
#define AA_BT_MSG_WIFI_INFO_RESP 3
#define AA_BT_MSG_WIFI_VER_REQ   4
#define AA_BT_MSG_WIFI_VER_RESP  5
#define AA_BT_MSG_WIFI_STATUS    6
#define AA_BT_MSG_WIFI_START_RSP 7


static volatile bool s_running = false;
static pthread_t     s_tid;
static bool          s_started = false;
static char          s_status[160] = "BT RFCOMM: initializing...";

static char     s_ssid[64]  = "AAHU-RPI3";
static char     s_psk[64]   = "12345678";
static char     s_ip[32]    = "192.168.4.1";
static uint16_t s_port      = 5288;
static char     s_last_phone_path[128] = "";
/* Keep a specific previously connected AA phone across reboot; never pick a
 * random phone from multiple saved BLE/Classic bonds. */
#define AA_LAST_PHONE_FILE "/vescfs/aa-last-phone.path"
static bool aa_phone_path_valid(const char *p)
{
    const char prefix[]="/org/bluez/hci0/dev_";
    if(!p||strncmp(p,prefix,sizeof(prefix)-1))return false;
    p+=sizeof(prefix)-1;if(strlen(p)!=17)return false;
    for(unsigned i=0;i<17;i++)if(i%3==2 ? p[i]!='_' : !isxdigit((unsigned char)p[i]))return false;
    return true;
}
static void aa_phone_load(void)
{
    FILE *f=fopen(AA_LAST_PHONE_FILE,"r");char path[128]={0};
    if(f){if(fgets(path,sizeof path,f)){path[strcspn(path,"\r\n")]=0;if(aa_phone_path_valid(path))snprintf(s_last_phone_path,sizeof s_last_phone_path,"%s",path);}fclose(f);}
}
static void aa_phone_save(const char *path)
{
    if(!aa_phone_path_valid(path))return;
    snprintf(s_last_phone_path,sizeof s_last_phone_path,"%s",path);
    FILE *f=fopen(AA_LAST_PHONE_FILE ".tmp","w");
    if(f){bool ok=fprintf(f,"%s\n",path)>0; if(fclose(f)!=0)ok=false;if(ok)rename(AA_LAST_PHONE_FILE ".tmp",AA_LAST_PHONE_FILE);}
}
static volatile bool s_connecting = false;
void aa_reconnect_manual(void);
static _Atomic bool s_reconnect_req = false;
static _Atomic bool s_forget_req = false;
static pthread_mutex_t phone_lock = PTHREAD_MUTEX_INITIALIZER;
static char selected_path[128], forget_path[128], phone_caption[80];
static _Atomic bool next_phone;
void rpi_aa_next_phone(void) { atomic_store(&next_phone,true); }
void rpi_aa_phone_caption(char *buf, unsigned len) {
    pthread_mutex_lock(&phone_lock);
    snprintf(buf,len,"%s",phone_caption);
    pthread_mutex_unlock(&phone_lock);
}
static _Atomic int s_saved_phone_state = -1;
static _Atomic unsigned s_forget_result = 0;
static _Atomic uint32_t s_forget_until_ms = 0;
static _Atomic uint32_t s_pair_until_ms = 0;
static _Atomic uint32_t s_manual_until_ms = 0;

void rpi_aa_manual_done(void)
{
    s_manual_until_ms = 0;
    s_reconnect_req = false;
}

bool rpi_aa_manual_window(void)
{
    if (!rpi_wifi_sta_aa_ready()) return false;
    uint32_t until = s_manual_until_ms;
    return (until != 0 && (int32_t)(until - rpi_tick_ms()) > 0);
}

static void set_status(const char *msg)
{
    snprintf(s_status, sizeof(s_status), "%s", msg);
    fprintf(stderr, "rpi_aa_bt: %s\n", s_status);
}

static void read_wlan0_bssid(char *out, size_t sz)
{
    snprintf(out, sz, "b8:27:eb:00:00:01");
    FILE *f = fopen("/sys/class/net/wlan0/address", "r");
    if (!f) return;
    if (fgets(out, (int)sz, f)) {
        size_t n = strlen(out);
        while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
    }
    fclose(f);
}

static void load_wifi_conf(void)
{
    rpi_aa_identity(s_ssid, sizeof s_ssid);

    FILE *f = fopen(AA_WIFI_CONF_PATH, "r");
    if (!f) return;

    char line[160];
    while (fgets(line, sizeof(line), f)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        if (line[0] == '#' || line[0] == '\0') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;
        if (strcmp(k, "PSK") == 0 && *v)  snprintf(s_psk, sizeof(s_psk), "%s", v);
        else if (strcmp(k, "IP") == 0 && *v)   snprintf(s_ip, sizeof(s_ip), "%s", v);
        else if (strcmp(k, "PORT") == 0 && *v) s_port = (uint16_t)atoi(v);
    }
    fclose(f);
}

/* Minimal protobuf encoder helpers for AA Wireless BT messages */
static size_t pb_put_varint(uint8_t *dst, uint64_t val)
{
    size_t n = 0;
    do {
        uint8_t b = (uint8_t)(val & 0x7F);
        val >>= 7;
        if (val) b |= 0x80;
        dst[n++] = b;
    } while (val);
    return n;
}

static size_t pb_put_string(uint8_t *dst, uint32_t field_num, const char *str)
{
    size_t len = strlen(str);
    size_t n = 0;
    n += pb_put_varint(dst + n, ((uint64_t)field_num << 3) | 2U); /* wire type 2: bytes/string */
    n += pb_put_varint(dst + n, (uint64_t)len);
    memcpy(dst + n, str, len);
    return n + len;
}

static size_t pb_put_int32(uint8_t *dst, uint32_t field_num, int32_t val)
{
    size_t n = 0;
    n += pb_put_varint(dst + n, ((uint64_t)field_num << 3) | 0U); /* wire type 0: varint */
    n += pb_put_varint(dst + n, (uint64_t)(uint32_t)val);
    return n;
}

static bool send_rfcomm_msg(int fd, uint16_t msg_id, const uint8_t *payload, size_t len)
{
    uint8_t hdr[4];
    hdr[0] = (uint8_t)((len >> 8) & 0xFF);
    hdr[1] = (uint8_t)(len & 0xFF);
    hdr[2] = (uint8_t)((msg_id >> 8) & 0xFF);
    hdr[3] = (uint8_t)(msg_id & 0xFF);

    if (write(fd, hdr, 4) != 4) return false;
    if (len > 0 && write(fd, payload, len) != (ssize_t)len) return false;
    return true;
}

static bool read_exact(int fd, uint8_t *buf, size_t len)
{
    size_t got = 0;
    while (got < len && s_running) {
        struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        int r = select(fd + 1, &rfds, NULL, NULL, &tv);
        if (r < 0) return false;
        if (r == 0) continue;
        ssize_t n = read(fd, buf + got, len - got);
        if (n <= 0) return false;
        got += (size_t)n;
    }
    return got == len;
}

static void send_wifi_start_request(int fd)
{
    uint8_t pb[128];
    size_t n = 0;
    n += pb_put_string(pb + n, 1, s_ip);
    n += pb_put_int32(pb + n, 2, (int32_t)s_port);
    send_rfcomm_msg(fd, AA_BT_MSG_WIFI_START_REQ, pb, n);
    fprintf(stderr, "rpi_aa_bt: sent WIFI_START_REQUEST (%s:%u)\n", s_ip, s_port);
}

static void send_wifi_info_response(int fd)
{
    load_wifi_conf();
    char bssid[32];
    read_wlan0_bssid(bssid, sizeof(bssid));

    uint8_t pb[256];
    size_t n = 0;
    n += pb_put_string(pb + n, 1, s_ssid);
    n += pb_put_string(pb + n, 2, s_psk);
    n += pb_put_string(pb + n, 3, bssid);
    n += pb_put_int32(pb + n, 4, 8); /* SecurityMode::WPA2_PERSONAL */
    n += pb_put_int32(pb + n, 5, 0); /* AccessPointType::STATIC */
    send_rfcomm_msg(fd, AA_BT_MSG_WIFI_INFO_RESP, pb, n);
    fprintf(stderr, "rpi_aa_bt: sent WIFI_INFO_RESPONSE (ssid=%s bssid=%s)\n", s_ssid, bssid);
}

static void handle_bt_client(int cfd)
{
    if (!rpi_aa_manual_window()) {
        fprintf(stderr, "rpi_aa_bt: AA auto-connect disabled in Settings — ignoring RFCOMM\n");
        close(cfd);
        return;
    }
    load_wifi_conf();
    set_status("BT RFCOMM: phone connected, sending WiFi credentials...");
    send_wifi_start_request(cfd);

    while (s_running) {
        uint8_t hdr[4];
        if (!read_exact(cfd, hdr, 4)) break;
        uint16_t plen   = (uint16_t)((hdr[0] << 8) | hdr[1]);
        uint16_t msg_id = (uint16_t)((hdr[2] << 8) | hdr[3]);

        uint8_t payload[512];
        if (plen > sizeof(payload)) break;
        if (plen > 0 && !read_exact(cfd, payload, plen)) break;

        fprintf(stderr, "rpi_aa_bt: rx msg_id=%u len=%u\n", msg_id, plen);
        switch (msg_id) {
        case AA_BT_MSG_WIFI_INFO_REQ:
            send_wifi_info_response(cfd);
            set_status("BT RFCOMM: WiFi credentials sent to phone");
            break;
        case AA_BT_MSG_WIFI_VER_REQ: {
            uint8_t ver[16];
            size_t vn = 0;
            vn += pb_put_int32(ver + vn, 1, 1);
            vn += pb_put_int32(ver + vn, 2, 0);
            send_rfcomm_msg(cfd, AA_BT_MSG_WIFI_VER_RESP, ver, vn);
            break;
        }
        case AA_BT_MSG_WIFI_START_RSP:
            set_status("BT RFCOMM: phone acknowledged WiFi start");
            break;
        case AA_BT_MSG_WIFI_STATUS:
            set_status("BT RFCOMM: phone reported WiFi connect status");
            break;
        default:
            break;
        }
    }

    close(cfd);
    char idle_msg[128];
    snprintf(idle_msg, sizeof(idle_msg), "BT Classic '%s': AA Wireless SDP ch %d ready", s_ssid, AA_BT_RFCOMM_CHANNEL);
    set_status(idle_msg);
}

#ifdef RPI_HAVE_DBUS

static void *client_thread_fn(void *arg)
{
    int fd = (int)(intptr_t)arg;
    handle_bt_client(fd);
    return NULL;
}

/* Minimal HFP-HF (Hands-Free Unit) AT handshake so Android sees a connected Car Audio HF
 * and triggers Android Auto Wireless over 4de17a00-52cb-11e6-bdf4-0800200c9a66. */
static void *hfp_thread_fn(void *arg)
{
    int fd = (int)(intptr_t)arg;
    fprintf(stderr, "rpi_aa_bt: HFP-HF connected (fd=%d), running SLC AT handshake\n", fd);

    const char *cmds[] = {
        "AT+BRSF=0\r",
        "AT+CIND=?\r",
        "AT+CIND?\r",
        "AT+CMER=3,0,0,1\r",
    };
    char buf[256];
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]) && s_running; i++) {
        if (write(fd, cmds[i], strlen(cmds[i])) <= 0) break;
        struct timeval tv = { .tv_sec = 0, .tv_usec = 300000 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        if (select(fd + 1, &rfds, NULL, NULL, &tv) > 0) {
            ssize_t n = read(fd, buf, sizeof(buf) - 1);
            if (n <= 0) break;
        }
    }
    fprintf(stderr, "rpi_aa_bt: HFP-HF SLC ready, holding link open for Android Auto\n");

    while (s_running) {
        struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        int r = select(fd + 1, &rfds, NULL, NULL, &tv);
        if (r < 0) break;
        if (r == 0) continue;
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        if (n <= 0) break;
    }
    fprintf(stderr, "rpi_aa_bt: HFP-HF disconnected\n");
    s_connecting = false;
    close(fd);
    return NULL;
}

static void append_opt_str(DBusMessageIter *dict, const char *key, const char *val)
{
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &val);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void append_opt_u16(DBusMessageIter *dict, const char *key, dbus_uint16_t val)
{
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "q", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT16, &val);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void append_opt_bool(DBusMessageIter *dict, const char *key, dbus_bool_t val)
{
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &val);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

/* Send raw HCI Write Scan Enable (0x0C1A) to control ONLY BT Classic (BR/EDR)
 * Inquiry/Page Scan without affecting BLE advertising or BLE Central links:
 *   0x00 = no scans (paired phone cannot see BT Classic AA in idle/debug)
 *   0x02 = Page Scan only (Connect button: paired phone can connect)
 *   0x03 = Inquiry + Page Scan (Pair button: visible for new pairing) */
static bool hci_set_bredr_scan(uint8_t wanted, bool changed)
{
    if (changed) {
        /* Align kernel scan updates with the button state. Older kernels
         * lack the parameter, so still verify the controller directly. */
        FILE *f = fopen("/sys/module/bluetooth/parameters/display_scan", "w");
        if (f) {
            fprintf(f, "%u\n", wanted);
            if (fclose(f)) return false;
        }
    }
    struct { sa_family_t family; uint16_t dev, channel; } addr = { AF_BLUETOOTH, 0, 0 };
    int fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, 1);
    if (fd < 0) return false;
    /* HCI_FILTER: event packets, Command Complete, Read Scan Enable. */
    struct { uint32_t type, events[2]; uint16_t opcode; } filter =
        { 1U << 4, { 1U << 14, 0 }, 0x0c19 };
    bool ok = false;
    if (setsockopt(fd, 0, 2, &filter, sizeof filter) ||
        bind(fd, (struct sockaddr *)&addr, sizeof addr)) goto out;
    for (int attempt = 0; attempt < 2; attempt++) {
        const uint8_t read_cmd[] = {1, 0x19, 0x0c, 0};
        struct pollfd pollfd = { fd, POLLIN, 0 };
        uint8_t reply[32];
        if (write(fd, read_cmd, sizeof read_cmd) != sizeof read_cmd ||
            poll(&pollfd, 1, 300) <= 0 ||
            read(fd, reply, sizeof reply) < 8 || reply[1] != 0x0e ||
            reply[4] != 0x19 || reply[5] != 0x0c || reply[6]) break;
        if (reply[7] == wanted) {
            ok = true;
            break;
        }
        if (attempt) break;
        fprintf(stderr, "rpi_aa_bt: Classic scan %02x -> %02x\n", reply[7], wanted);
        const uint8_t cmd[] = {1, 0x1a, 0x0c, 1, wanted};
        if (write(fd, cmd, sizeof cmd) != sizeof cmd) break;
    }
out:
    close(fd);
    return ok;
}

static bool set_adapter_flag(DBusConnection *conn, const char *prop, dbus_bool_t value)
{
    DBusMessage *msg = dbus_message_new_method_call("org.bluez", "/org/bluez/hci0",
        DBUS_INTERFACE_PROPERTIES, "Set");
    if (!msg) return false;
    const char *iface = "org.bluez.Adapter1";
    DBusMessageIter it, var;
    dbus_message_iter_init_append(msg, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &prop);
    dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "b", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &value);
    dbus_message_iter_close_container(&it, &var);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(conn, msg, 1000, NULL);
    dbus_message_unref(msg);
    if (!reply) return false;
    dbus_message_unref(reply);
    return true;
}

static void set_adapter_alias(DBusConnection *conn, const char *alias)
{
    DBusMessage *msg = dbus_message_new_method_call(
        "org.bluez", "/org/bluez/hci0",
        "org.freedesktop.DBus.Properties", "Set");
    if (!msg) return;

    const char *iface = "org.bluez.Adapter1";
    const char *prop  = "Alias";
    DBusMessageIter it, var;
    dbus_message_iter_init_append(msg, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &prop);
    dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &alias);
    dbus_message_iter_close_container(&it, &var);

    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(conn, msg, 2000, &err);
    dbus_message_unref(msg);
    if (reply) dbus_message_unref(reply);
    if (dbus_error_is_set(&err)) dbus_error_free(&err);
}

static bool register_hfp_profile(DBusConnection *conn)
{
    DBusMessage *msg = dbus_message_new_method_call(
        "org.bluez", "/org/bluez",
        "org.bluez.ProfileManager1", "RegisterProfile");
    if (!msg) return false;

    const char *path = HFP_HF_PROFILE_PATH;
    const char *uuid = HFP_HF_UUID;
    DBusMessageIter it, opts;
    dbus_message_iter_init_append(msg, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &path);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &uuid);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &opts);
    /* Omit Role and Channel so BlueZ both advertises HFP-HF (0x111E) in SDP
     * and resolves the phone's HFP-AG (0x111F) RFCOMM channel via SDP instead
     * of hardcoding a channel that Android rejects with Connection refused. */
    append_opt_str(&opts,  "Name", "Hands-Free unit");
    append_opt_u16(&opts,  "Version", 0x0107);
    append_opt_bool(&opts, "AutoConnect", FALSE);
    append_opt_bool(&opts, "RequireAuthentication", FALSE);
    append_opt_bool(&opts, "RequireAuthorization", FALSE);
    dbus_message_iter_close_container(&it, &opts);

    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(conn, msg, 3000, &err);
    dbus_message_unref(msg);
    bool ok = false;
    if (reply) {
        ok = (dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_ERROR);
        dbus_message_unref(reply);
    }
    if (dbus_error_is_set(&err)) {
        fprintf(stderr, "rpi_aa_bt: RegisterProfile(HFP) failed: %s\n", err.message ? err.message : err.name);
        dbus_error_free(&err);
    }
    return ok;
}

static bool register_aa_profile(DBusConnection *conn)
{
    DBusMessage *msg = dbus_message_new_method_call(
        "org.bluez", "/org/bluez",
        "org.bluez.ProfileManager1", "RegisterProfile");
    if (!msg) return false;

    const char *path = AA_BT_PROFILE_PATH;
    const char *uuid = AA_BT_UUID;
    DBusMessageIter it, opts;
    dbus_message_iter_init_append(msg, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &path);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &uuid);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &opts);
    append_opt_str(&opts,  "Name", "Android Auto");
    append_opt_str(&opts,  "Role", "server");
    append_opt_u16(&opts,  "Channel", AA_BT_RFCOMM_CHANNEL);
    append_opt_bool(&opts, "AutoConnect", FALSE);
    append_opt_bool(&opts, "RequireAuthentication", FALSE);
    append_opt_bool(&opts, "RequireAuthorization", FALSE);
    dbus_message_iter_close_container(&it, &opts);

    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(conn, msg, 3000, &err);
    dbus_message_unref(msg);
    bool ok = false;
    if (reply) {
        ok = (dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_ERROR);
        dbus_message_unref(reply);
    }
    if (dbus_error_is_set(&err)) {
        fprintf(stderr, "rpi_aa_bt: RegisterProfile failed: %s\n", err.message ? err.message : err.name);
        dbus_error_free(&err);
    }
    return ok;
}

static void register_pairing_agent(DBusConnection *conn)
{
    const char *path = AA_BT_AGENT_PATH;
    const char *cap  = "NoInputNoOutput";

    DBusMessage *msg = dbus_message_new_method_call(
        "org.bluez", "/org/bluez",
        "org.bluez.AgentManager1", "RegisterAgent");
    if (msg) {
        DBusMessageIter it;
        dbus_message_iter_init_append(msg, &it);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &path);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &cap);
        DBusError err;
        dbus_error_init(&err);
        DBusMessage *reply = dbus_connection_send_with_reply_and_block(conn, msg, 2000, &err);
        dbus_message_unref(msg);
        if (reply) dbus_message_unref(reply);
        if (dbus_error_is_set(&err)) dbus_error_free(&err);
    }

    msg = dbus_message_new_method_call(
        "org.bluez", "/org/bluez",
        "org.bluez.AgentManager1", "RequestDefaultAgent");
    if (msg) {
        DBusMessageIter it;
        dbus_message_iter_init_append(msg, &it);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &path);
        DBusError err;
        dbus_error_init(&err);
        DBusMessage *reply = dbus_connection_send_with_reply_and_block(conn, msg, 2000, &err);
        dbus_message_unref(msg);
        if (reply) dbus_message_unref(reply);
        if (dbus_error_is_set(&err)) dbus_error_free(&err);
    }
}

static DBusHandlerResult on_aa_dbus_message(DBusConnection *conn, DBusMessage *msg, void *user_data)
{
    (void)user_data;
    const char *path = dbus_message_get_path(msg);
    if (!path) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    bool pairing = rpi_aa_bt_is_pairing();
    bool manual = rpi_aa_manual_window();
    if ((!manual && dbus_message_is_method_call(msg, "org.bluez.Profile1", "NewConnection")) ||
        (!pairing && (dbus_message_is_method_call(msg, "org.bluez.Agent1", "RequestConfirmation") ||
                      dbus_message_is_method_call(msg, "org.bluez.Agent1", "RequestAuthorization"))) ||
        (!manual && !pairing && dbus_message_is_method_call(msg, "org.bluez.Agent1", "AuthorizeService"))) {
        DBusMessage *reply = dbus_message_new_error(msg, "org.bluez.Error.Rejected",
                                                    "Press Connect on the display first");
        if (reply) {
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    /* 1. org.bluez.Profile1 callbacks */
    if (strcmp(path, AA_BT_PROFILE_PATH) == 0) {
        if (dbus_message_is_method_call(msg, "org.bluez.Profile1", "NewConnection")) {
            DBusMessageIter it;
            int fd = -1;
            const char *dev = NULL;
            if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_OBJECT_PATH) {
                dbus_message_iter_get_basic(&it, &dev);
                if (dbus_message_iter_next(&it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UNIX_FD) {
                    dbus_message_iter_get_basic(&it, &fd);
                }
            }
            fprintf(stderr, "rpi_aa_bt: Profile1.NewConnection dev=%s fd=%d\n", dev ? dev : "?", fd);
            if (fd >= 0) {
                aa_phone_save(dev);
                int dup_fd = dup(fd);
                if (dup_fd >= 0) {
                    pthread_t ctid;
                    if (pthread_create(&ctid, NULL, client_thread_fn, (void *)(intptr_t)dup_fd) == 0) {
                        pthread_detach(ctid);
                    } else {
                        close(dup_fd);
                    }
                }
            }
            DBusMessage *reply = dbus_message_new_method_return(msg);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_method_call(msg, "org.bluez.Profile1", "RequestDisconnection") ||
            dbus_message_is_method_call(msg, "org.bluez.Profile1", "Release")) {
            DBusMessage *reply = dbus_message_new_method_return(msg);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
    }

    /* 1b. org.bluez.Profile1 callbacks for HFP-HF (0x111E) */
    if (strcmp(path, HFP_HF_PROFILE_PATH) == 0) {
        if (dbus_message_is_method_call(msg, "org.bluez.Profile1", "NewConnection")) {
            DBusMessageIter it;
            int fd = -1;
            const char *dev = NULL;
            if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_OBJECT_PATH) {
                dbus_message_iter_get_basic(&it, &dev);
                if (dbus_message_iter_next(&it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UNIX_FD) {
                    dbus_message_iter_get_basic(&it, &fd);
                }
            }
            fprintf(stderr, "rpi_aa_bt: HFP.NewConnection dev=%s fd=%d\n", dev ? dev : "?", fd);
            if (dev && *dev) {
                snprintf(s_last_phone_path, sizeof(s_last_phone_path), "%s", dev);
            }
            s_connecting = true;
            if (fd >= 0) {
                int dup_fd = dup(fd);
                if (dup_fd >= 0) {
                    pthread_t htid;
                    if (pthread_create(&htid, NULL, hfp_thread_fn, (void *)(intptr_t)dup_fd) == 0) {
                        pthread_detach(htid);
                    } else {
                        close(dup_fd);
                    }
                }
            }
            DBusMessage *reply = dbus_message_new_method_return(msg);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_method_call(msg, "org.bluez.Profile1", "RequestDisconnection") ||
            dbus_message_is_method_call(msg, "org.bluez.Profile1", "Release")) {
            DBusMessage *reply = dbus_message_new_method_return(msg);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
    }

    /* 2. org.bluez.Agent1 Just-Works auto-accept pairing */
    if (strcmp(path, AA_BT_AGENT_PATH) == 0) {
        if (dbus_message_is_method_call(msg, "org.bluez.Agent1", "RequestConfirmation") ||
            dbus_message_is_method_call(msg, "org.bluez.Agent1", "RequestAuthorization") ||
            dbus_message_is_method_call(msg, "org.bluez.Agent1", "AuthorizeService") ||
            dbus_message_is_method_call(msg, "org.bluez.Agent1", "Cancel") ||
            dbus_message_is_method_call(msg, "org.bluez.Agent1", "Release")) {
            fprintf(stderr, "rpi_aa_bt: Agent1.%s -> auto-accepted\n", dbus_message_get_member(msg));
            DBusMessage *reply = dbus_message_new_method_return(msg);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
    }

    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

/* Find a paired Android phone in BlueZ ObjectManager (skips BLE-only peripherals
 * like JK-BMS / VESC by requiring Paired=true and HFP-AG 0000111f or AA UUID). */
static int find_phone(DBusConnection *conn, char *out, size_t out_sz, bool *out_connected, bool forget)
{
    if (out_connected) *out_connected = false;
    DBusMessage *msg = dbus_message_new_method_call(
        "org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
    if (!msg) return -1;
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *rep = dbus_connection_send_with_reply_and_block(conn, msg, 2000, &err);
    dbus_message_unref(msg);
    if (!rep) {
        if (dbus_error_is_set(&err)) dbus_error_free(&err);
        return -1;
    }

    int found = 0;
    struct { char path[128], name[40]; bool connected; } phones[16];
    int selected = -1, last = -1;
    DBusMessageIter root, objs;
    if (dbus_message_iter_init(rep, &root) &&
        dbus_message_iter_get_arg_type(&root) == DBUS_TYPE_ARRAY) {
        dbus_message_iter_recurse(&root, &objs);
        while (dbus_message_iter_get_arg_type(&objs) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter oent, ifaces;
            const char *opath = NULL;
            dbus_message_iter_recurse(&objs, &oent);
            dbus_message_iter_get_basic(&oent, &opath);
            dbus_message_iter_next(&oent);
            dbus_message_iter_recurse(&oent, &ifaces);

            while (dbus_message_iter_get_arg_type(&ifaces) == DBUS_TYPE_DICT_ENTRY) {
                DBusMessageIter ient, props;
                const char *iname = NULL;
                dbus_message_iter_recurse(&ifaces, &ient);
                dbus_message_iter_get_basic(&ient, &iname);
                dbus_message_iter_next(&ient);
                dbus_message_iter_recurse(&ient, &props);

                if (strcmp(iname, "org.bluez.Device1") == 0 && opath) {
                    bool paired = false, is_phone = false, is_conn = false, phone_class = false;
                    const char *name = NULL;
                    bool computer = false;
                    while (dbus_message_iter_get_arg_type(&props) == DBUS_TYPE_DICT_ENTRY) {
                        DBusMessageIter pent, pval;
                        const char *pk = NULL;
                        dbus_message_iter_recurse(&props, &pent);
                        dbus_message_iter_get_basic(&pent, &pk);
                        dbus_message_iter_next(&pent);
                        dbus_message_iter_recurse(&pent, &pval);
                        int vt = dbus_message_iter_get_arg_type(&pval);
                        if (strcmp(pk,"Name")==0 && vt==DBUS_TYPE_STRING) {
                            dbus_message_iter_get_basic(&pval,&name);
                        } else if (strcmp(pk, "Paired") == 0 && vt == DBUS_TYPE_BOOLEAN) {
                            dbus_bool_t b = FALSE;
                            dbus_message_iter_get_basic(&pval, &b);
                            paired = (b != FALSE);
                        } else if (strcmp(pk, "Connected") == 0 && vt == DBUS_TYPE_BOOLEAN) {
                            dbus_bool_t b = FALSE;
                            dbus_message_iter_get_basic(&pval, &b);
                            is_conn = (b != FALSE);
                        } else if (forget && strcmp(pk, "Icon") == 0 && vt == DBUS_TYPE_STRING) {
                            const char *icon = NULL;
                            dbus_message_iter_get_basic(&pval, &icon);
                            phone_class |= icon && strcmp(icon, "phone") == 0;
                        } else if (forget && strcmp(pk, "Class") == 0 && vt == DBUS_TYPE_UINT32) {
                            dbus_uint32_t cls = 0;
                            dbus_message_iter_get_basic(&pval, &cls);
                            computer = (cls & 0x1f00u) == 0x0100u;
                            phone_class |= (cls & 0x1f00u) == 0x0200u;
                        } else if (forget && strcmp(pk, "Appearance") == 0 && vt == DBUS_TYPE_UINT16) {
                            dbus_uint16_t appearance = 0;
                            dbus_message_iter_get_basic(&pval, &appearance);
                            phone_class |= (appearance & 0xffc0u) == 0x0040u;
                        } else if (strcmp(pk, "UUIDs") == 0 && vt == DBUS_TYPE_ARRAY) {
                            DBusMessageIter uit;
                            dbus_message_iter_recurse(&pval, &uit);
                            while (dbus_message_iter_get_arg_type(&uit) == DBUS_TYPE_STRING) {
                                const char *u = NULL;
                                dbus_message_iter_get_basic(&uit, &u);
                                if (u && (strstr(u, "0000111f") || strstr(u, "0000111F") ||
                                          strstr(u, "4de17a00") || strstr(u, "4DE17A00"))) {
                                    is_phone = true;
                                }
                                dbus_message_iter_next(&uit);
                            }
                        }
                        dbus_message_iter_next(&props);
                    }
                    if (paired && !computer && (is_phone || phone_class) &&
                        aa_phone_path_valid(opath) && found < 16) {
                        if (!strcmp(opath,s_last_phone_path)) last=found;
                        snprintf(phones[found].path,128,"%s",opath);
                        snprintf(phones[found].name,40,"%.30s",name ? name : "Phone");
                        for(char *q=phones[found].name; *q; ++q)
                            if ((unsigned char)*q < 32 || (unsigned char)*q > 126) *q='?';
                        phones[found].connected=is_conn;
                        found++;
                    }
                }
                dbus_message_iter_next(&ifaces);
            }
            dbus_message_iter_next(&objs);
        }
    }
    dbus_message_unref(rep);
    pthread_mutex_lock(&phone_lock);
    for(int i=0;i<found;i++) if(!strcmp(phones[i].path,selected_path)) selected=i;
    if(found==1) selected=0;
    else if(selected<0) selected=last;
    if(atomic_exchange(&next_phone,false) && found>1) selected=(selected+1)%found;
    selected_path[0]=phone_caption[0]=0;
    if(selected>=0) {
        snprintf(selected_path,sizeof selected_path,"%s",phones[selected].path);
        snprintf(out,out_sz,"%s",selected_path);
        if(out_connected) *out_connected=phones[selected].connected;
        snprintf(phone_caption,sizeof phone_caption,"%s [%s]%s",phones[selected].name,
                 selected_path+strlen(selected_path)-5,found>1 ? "  - tap to change" : "");
    } else if(found>1) {
        snprintf(phone_caption,sizeof phone_caption,"%d saved phones - tap to select",found);
    }
    pthread_mutex_unlock(&phone_lock);
    return selected>=0 ? 1 : found;
}

static bool find_paired_phone_path(DBusConnection *conn, char *out, size_t out_sz, bool *out_connected)
{
    return find_phone(conn, out, out_sz, out_connected, false) == 1;
}

static bool remove_phone(DBusConnection *conn, const char *path)
{
    DBusMessage *msg = dbus_message_new_method_call("org.bluez", "/org/bluez/hci0",
                                                   "org.bluez.Adapter1", "RemoveDevice");
    if (!msg) return false;
    DBusError err = DBUS_ERROR_INIT;
    DBusMessage *reply = NULL;
    if (dbus_message_append_args(msg, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_INVALID))
        reply = dbus_connection_send_with_reply_and_block(conn, msg, 4000, &err);
    dbus_message_unref(msg);
    bool ok = reply != NULL;
    if (reply) dbus_message_unref(reply);
    if (!ok) fprintf(stderr, "rpi_aa_bt: Forget phone failed: %s\n", err.message ? err.message : "no reply");
    dbus_error_free(&err);
    return ok;
}

static void forget_phone_on_worker(DBusConnection *conn)
{
    if (rpi_aa_server_is_connected()) return;
    rpi_aa_manual_done();
    s_pair_until_ms = 0;
    char path[128] = "";
    int n = find_phone(conn, path, sizeof path, NULL, true);
    unsigned result;
    char requested[128];
    pthread_mutex_lock(&phone_lock);
    snprintf(requested, sizeof requested,"%s",forget_path);
    pthread_mutex_unlock(&phone_lock);
    if (n < 0) result = 4;
    else if (n == 0) result = 2;
    else if (n > 1) result = 3;
    else if (strcmp(path,requested)!=0) result = 4;
    else if (remove_phone(conn, path)) {
        s_last_phone_path[0] = '\0';
        unlink(AA_LAST_PHONE_FILE);
        result = 1;
    } else result = 4;
    fprintf(stderr, "rpi_aa_bt: Forget phone result=%u\n", result);
    s_forget_result = result;
    s_forget_until_ms = rpi_tick_ms() + 15000U;
    /* Forget and Pair are independent operations. */
    if (result == 1 || result == 2) {
        char remaining[128] = "";
        int nleft = find_phone(conn, remaining, sizeof remaining, NULL, true);
        if (nleft >= 0) atomic_store(&s_saved_phone_state, nleft);
    }
}

static bool aa_dbus_call_device_profile(DBusConnection *conn, const char *path,
                                        const char *uuid, int timeout_ms)
{
    DBusMessage *m = dbus_message_new_method_call("org.bluez", path, "org.bluez.Device1", "ConnectProfile");
    if (!m) return false;
    dbus_message_append_args(m, DBUS_TYPE_STRING, &uuid, DBUS_TYPE_INVALID);
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *rep = dbus_connection_send_with_reply_and_block(conn, m, timeout_ms, &err);
    dbus_message_unref(m);
    if (rep) {
        dbus_message_unref(rep);
        return true;
    }
    if (dbus_error_is_set(&err)) {
        fprintf(stderr, "rpi_aa_bt: ConnectProfile(%s, %s): %s\n", path, uuid, err.message);
        dbus_error_free(&err);
    }
    return false;
}

static bool aa_dbus_call_device(DBusConnection *conn, const char *path,
                                const char *method, int timeout_ms)
{
    DBusMessage *m = dbus_message_new_method_call("org.bluez", path, "org.bluez.Device1", method);
    if (!m) return false;
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *rep = dbus_connection_send_with_reply_and_block(conn, m, timeout_ms, &err);
    dbus_message_unref(m);
    if (rep) {
        dbus_message_unref(rep);
        return true;
    }
    if (dbus_error_is_set(&err)) {
        fprintf(stderr, "rpi_aa_bt: %s(%s): %s\n", method, path, err.message);
        dbus_error_free(&err);
    }
    return false;
}

static bool unregister_profile(DBusConnection *conn, const char *path)
{
    DBusMessage *msg = dbus_message_new_method_call("org.bluez", "/org/bluez",
        "org.bluez.ProfileManager1", "UnregisterProfile");
    if (!msg) return false;
    DBusError err = DBUS_ERROR_INIT;
    DBusMessage *reply = NULL;
    if (dbus_message_append_args(msg, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_INVALID))
        reply = dbus_connection_send_with_reply_and_block(conn, msg, 1500, &err);
    dbus_message_unref(msg);
    bool ok = reply || dbus_error_has_name(&err, "org.bluez.Error.DoesNotExist");
    if (reply) dbus_message_unref(reply);
    if (!ok) fprintf(stderr, "rpi_aa_bt: unregister %s failed: %s\n", path,
                     err.message ? err.message : "no reply");
    dbus_error_free(&err);
    return ok;
}

static void *bt_thread(void *arg)
{
    (void)arg;
    load_wifi_conf();

    DBusError err;
    dbus_error_init(&err);

    DBusConnection *conn = NULL;
    while (s_running && !conn) {
        conn = dbus_bus_get_private(DBUS_BUS_SYSTEM, &err);
        if (dbus_error_is_set(&err)) {
            dbus_error_free(&err);
            usleep(1000000);
        }
    }
    if (!conn) return NULL;

    dbus_connection_add_filter(conn, on_aa_dbus_message, NULL, NULL);

    /* Wait for BlueZ and register AA Wireless SDP + HFP-HF (0x111E) + Just-Works pairing agent */
    bool prof_ok = false;
    bool hfp_ok = false;
    bool paused = false;
    int pairing = -1;
    int bredr_scan = -1;
    uint32_t next_scan_check = 0;
    uint32_t next_phone_check = 0;
    register_pairing_agent(conn);
    while (s_running) {
        /* Local root-owned requests exercise the exact same UI actions. */
        if (unlink("/run/vesc-display-aa-pair.request") == 0 && !rpi_aa_bt_is_pairing()) aa_pair_toggle();
        if (unlink("/run/vesc-display-aa-connect.request") == 0) aa_reconnect_manual();
        if (unlink("/run/vesc-display-aa-forget.request") == 0) aa_forget_phone();
        if (atomic_exchange(&s_forget_req, false)) forget_phone_on_worker(conn);
        uint32_t now = rpi_tick_ms();
        if ((int32_t)(now - next_phone_check) >= 0) {
            char saved[128] = "";
            int n = find_phone(conn, saved, sizeof saved, NULL, true);
            atomic_store(&s_saved_phone_state, n);
            next_phone_check = now + 1500U;
        }
        bool active = rpi_wifi_sta_aa_ready() && rpi_aa_server_is_connected();
        uint32_t pair_until = s_pair_until_ms;
        bool want_pair = !active &&
                         pair_until != 0 && ((int32_t)(pair_until - rpi_tick_ms()) > 0);
        if (!want_pair && pair_until != 0) s_pair_until_ms = 0;
        bool manual = rpi_aa_manual_window();
        if (s_reconnect_req && (int32_t)(s_manual_until_ms-rpi_tick_ms()) <= 0) s_reconnect_req = false;
        if (pairing != (int)want_pair) {
            if (want_pair) load_wifi_conf();
            set_adapter_alias(conn, s_ssid);
            bool ok1 = set_adapter_flag(conn, "Pairable", want_pair ? TRUE : FALSE);
            bool ok2 = set_adapter_flag(conn, "Discoverable", want_pair ? TRUE : FALSE);
            if (ok1 && ok2) {
                pairing = (int)want_pair;
                bredr_scan = -1; /* re-apply HCI scan mask after BlueZ property change */
                fprintf(stderr, "rpi_aa_bt: BT Classic advertising/pairing %s (alias=%s)\n",
                        want_pair ? "ON (60s)" : "OFF",
                        s_ssid);
            } else {
                usleep(200000);
            }
        }
        /* Accept pages from known phones even when projection is idle. */
        int want_scan = want_pair ? 0x03 : 0x02;
        if (bredr_scan != want_scan || (int32_t)(rpi_tick_ms() - next_scan_check) >= 0) {
            bool ok = hci_set_bredr_scan((uint8_t)want_scan, bredr_scan != want_scan);
            bredr_scan = ok ? want_scan : -1;
            next_scan_check = rpi_tick_ms() + 2000U;
        }
        if (!manual && !active) {
            if (prof_ok && unregister_profile(conn, AA_BT_PROFILE_PATH)) prof_ok = false;
            if (hfp_ok && unregister_profile(conn, HFP_HF_PROFILE_PATH)) hfp_ok = false;
            if (!paused) set_status("Wireless AA idle: waiting for display button");
            paused = true;
            s_connecting = false;
            dbus_connection_read_write_dispatch(conn, 250);
            if (prof_ok || hfp_ok) usleep(1000000);
            continue;
        }
        paused = false;
        if (!prof_ok) {
            load_wifi_conf();
            if (!hfp_ok) {
                hfp_ok = register_hfp_profile(conn);
                if (hfp_ok) fprintf(stderr, "rpi_aa_bt: HFP-HF (0x111E) SDP profile registered\n");
            }
            prof_ok = register_aa_profile(conn);
            if (!prof_ok) {
                usleep(2000000);
                continue;
            }
            char msg[128];
            snprintf(msg, sizeof(msg), "BT Classic '%s': AA Wireless SDP ch %d ready", s_ssid, AA_BT_RFCOMM_CHANNEL);
            set_status(msg);
        }
        dbus_connection_read_write_dispatch(conn, 100);
        if (s_connecting && s_manual_until_ms != 0 &&
            (int32_t)(s_manual_until_ms - rpi_tick_ms()) <= 0) {
            s_connecting = false;
        }
        if (s_reconnect_req && rpi_aa_manual_window()) {
            s_reconnect_req = false;
            bool was_conn = false;
            char phone_path[128] = "";
            int saved_count = find_phone(conn, phone_path, sizeof phone_path, &was_conn, true);
            if (saved_count != 1) phone_path[0] = 0;
            else snprintf(s_last_phone_path, sizeof s_last_phone_path, "%s", phone_path);

            if (phone_path[0]) {
                s_connecting = true;
                set_status("Connecting to phone...");
                fprintf(stderr, "rpi_aa_bt: manual reconnect -> %s (was_conn=%d)\n",
                        phone_path, (int)was_conn);
                /* Device1.Disconnect also tears down the companion BLE link. */
                if (!aa_dbus_call_device_profile(conn, phone_path,
                        "0000111f-0000-1000-8000-00805f9b34fb", 6000))
                    set_status("Waiting for phone to connect");
            } else {
                s_connecting = false;
                set_status("No paired phone — pair the AAHU device in Bluetooth");
            }
        }
    }

    hci_set_bredr_scan(0x02, true);
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    return NULL;
}

#else /* !RPI_HAVE_DBUS fallback */

/* Find a paired Android phone in BlueZ ObjectManager (skips BLE-only peripherals
 * like JK-BMS / VESC by requiring Paired=true and HFP-AG 0000111f or AA UUID). */
static bool find_paired_phone_path(DBusConnection *conn, char *out, size_t out_sz, bool *out_connected)
{
    if (out_connected) *out_connected = false;
    DBusMessage *msg = dbus_message_new_method_call(
        "org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
    if (!msg) return false;
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *rep = dbus_connection_send_with_reply_and_block(conn, msg, 2000, &err);
    dbus_message_unref(msg);
    if (!rep) {
        if (dbus_error_is_set(&err)) dbus_error_free(&err);
        return false;
    }

    bool found = false;
    DBusMessageIter root, objs;
    if (dbus_message_iter_init(rep, &root) &&
        dbus_message_iter_get_arg_type(&root) == DBUS_TYPE_ARRAY) {
        dbus_message_iter_recurse(&root, &objs);
        while (!found && dbus_message_iter_get_arg_type(&objs) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter oent, ifaces;
            const char *opath = NULL;
            dbus_message_iter_recurse(&objs, &oent);
            dbus_message_iter_get_basic(&oent, &opath);
            dbus_message_iter_next(&oent);
            dbus_message_iter_recurse(&oent, &ifaces);

            while (!found && dbus_message_iter_get_arg_type(&ifaces) == DBUS_TYPE_DICT_ENTRY) {
                DBusMessageIter ient, props;
                const char *iname = NULL;
                dbus_message_iter_recurse(&ifaces, &ient);
                dbus_message_iter_get_basic(&ient, &iname);
                dbus_message_iter_next(&ient);
                dbus_message_iter_recurse(&ient, &props);

                if (strcmp(iname, "org.bluez.Device1") == 0 && opath) {
                    bool paired = false, is_phone = false, is_conn = false;
                    while (dbus_message_iter_get_arg_type(&props) == DBUS_TYPE_DICT_ENTRY) {
                        DBusMessageIter pent, pval;
                        const char *pk = NULL;
                        dbus_message_iter_recurse(&props, &pent);
                        dbus_message_iter_get_basic(&pent, &pk);
                        dbus_message_iter_next(&pent);
                        dbus_message_iter_recurse(&pent, &pval);
                        int vt = dbus_message_iter_get_arg_type(&pval);
                        if (strcmp(pk, "Paired") == 0 && vt == DBUS_TYPE_BOOLEAN) {
                            dbus_bool_t b = FALSE;
                            dbus_message_iter_get_basic(&pval, &b);
                            paired = (b != FALSE);
                        } else if (strcmp(pk, "Connected") == 0 && vt == DBUS_TYPE_BOOLEAN) {
                            dbus_bool_t b = FALSE;
                            dbus_message_iter_get_basic(&pval, &b);
                            is_conn = (b != FALSE);
                        } else if (strcmp(pk, "UUIDs") == 0 && vt == DBUS_TYPE_ARRAY) {
                            DBusMessageIter uit;
                            dbus_message_iter_recurse(&pval, &uit);
                            while (dbus_message_iter_get_arg_type(&uit) == DBUS_TYPE_STRING) {
                                const char *u = NULL;
                                dbus_message_iter_get_basic(&uit, &u);
                                if (u && (strstr(u, "0000111f") || strstr(u, "0000111F") ||
                                          strstr(u, "4de17a00") || strstr(u, "4DE17A00"))) {
                                    is_phone = true;
                                }
                                dbus_message_iter_next(&uit);
                            }
                        }
                        dbus_message_iter_next(&props);
                    }
                    if (paired && is_phone) {
                        snprintf(out, out_sz, "%s", opath);
                        if (out_connected) *out_connected = is_conn;
                        found = true;
                    }
                }
                dbus_message_iter_next(&ifaces);
            }
            dbus_message_iter_next(&objs);
        }
    }
    dbus_message_unref(rep);
    return found;
}

static bool aa_dbus_call_device_profile(DBusConnection *conn, const char *path,
                                        const char *uuid, int timeout_ms)
{
    DBusMessage *m = dbus_message_new_method_call("org.bluez", path, "org.bluez.Device1", "ConnectProfile");
    if (!m) return false;
    dbus_message_append_args(m, DBUS_TYPE_STRING, &uuid, DBUS_TYPE_INVALID);
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *rep = dbus_connection_send_with_reply_and_block(conn, m, timeout_ms, &err);
    dbus_message_unref(m);
    if (rep) {
        dbus_message_unref(rep);
        return true;
    }
    if (dbus_error_is_set(&err)) {
        fprintf(stderr, "rpi_aa_bt: ConnectProfile(%s, %s): %s\n", path, uuid, err.message);
        dbus_error_free(&err);
    }
    return false;
}

static bool aa_dbus_call_device(DBusConnection *conn, const char *path,
                                const char *method, int timeout_ms)
{
    DBusMessage *m = dbus_message_new_method_call("org.bluez", path, "org.bluez.Device1", method);
    if (!m) return false;
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *rep = dbus_connection_send_with_reply_and_block(conn, m, timeout_ms, &err);
    dbus_message_unref(m);
    if (rep) {
        dbus_message_unref(rep);
        return true;
    }
    if (dbus_error_is_set(&err)) {
        fprintf(stderr, "rpi_aa_bt: %s(%s): %s\n", method, path, err.message);
        dbus_error_free(&err);
    }
    return false;
}

static void *bt_thread(void *arg)
{
    (void)arg;
    load_wifi_conf();

    int lfd = -1;
    while (s_running) {
        if (lfd < 0) {
            int s = socket(AF_BLUETOOTH, SOCK_STREAM | SOCK_CLOEXEC, BTPROTO_RFCOMM);
            if (s < 0) {
                set_status("BT RFCOMM: waiting for Bluetooth stack (hci0)...");
                usleep(3000000);
                continue;
            }
            struct rpi_sockaddr_rc addr;
            memset(&addr, 0, sizeof(addr));
            addr.rc_family  = AF_BLUETOOTH;
            addr.rc_channel = AA_BT_RFCOMM_CHANNEL;
            if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(s, 1) < 0) {
                close(s);
                set_status("BT RFCOMM: bind ch 8 waiting for hci0...");
                usleep(3000000);
                continue;
            }
            lfd = s;
            set_status("BT RFCOMM: listening on ch 8 (SSID credentials ready)");
        }

        struct timeval tv = { .tv_sec = 0, .tv_usec = 500000 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(lfd, &rfds);
        int r = select(lfd + 1, &rfds, NULL, NULL, &tv);
        if (r <= 0) continue;

        int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
        if (cfd >= 0) {
            handle_bt_client(cfd);
        }
    }

    if (lfd >= 0) close(lfd);
    return NULL;
}

#endif /* RPI_HAVE_DBUS */

void rpi_aa_bt_start(void)
{
    aa_phone_load();
    if (s_running) return;
    s_running = true;
    if (pthread_create(&s_tid, NULL, bt_thread, NULL) == 0) {
        s_started = true;
    }
}

void rpi_aa_bt_stop(void)
{
    if (!s_running) return;
    s_running = false;
    if (s_started) {
        pthread_join(s_tid, NULL);
        s_started = false;
    }
}

const char *rpi_aa_bt_status(void)
{
    return s_status;
}

const char *rpi_aa_bt_ssid(void)
{
    return s_ssid;
}

bool rpi_aa_bt_is_connecting(void)
{
    return s_connecting || s_reconnect_req;
}

int rpi_aa_bt_saved_phone_state(void)
{
    return atomic_load(&s_saved_phone_state);
}

bool rpi_aa_bt_is_pairing(void)
{
    uint32_t u = s_pair_until_ms;
    return u != 0 && ((int32_t)(u - rpi_tick_ms()) > 0);
}

/* Wired to main/idle_screen.c "Pair" button — toggles AA BT Classic discoverable/pairable for 60s */
void aa_pair_toggle(void)
{
    if (rpi_aa_bt_is_pairing()) {
        s_pair_until_ms = 0;
        rpi_aa_manual_done();
    } else {
        s_pair_until_ms = rpi_tick_ms() + 60000U;
        s_manual_until_ms = s_pair_until_ms;
        s_reconnect_req = false;
        rpi_wifi_sta_request_aa();
    }
}

/* Wired to main/idle_screen.c "Connect" button */
void aa_reconnect_manual(void)
{
    if (rpi_aa_server_is_connected()) return;
    s_pair_until_ms = 0;
    s_manual_until_ms = rpi_tick_ms() + 60000U;
    s_reconnect_req = true;
    rpi_wifi_sta_request_aa();
}

/* UI request is asynchronous. Never remove bonds during live projection. */
bool aa_forget_phone_supported(void)
{
#ifdef RPI_HAVE_DBUS
    return true;
#else
    return false;
#endif
}
void aa_forget_phone(void)
{
#ifdef RPI_HAVE_DBUS
    if (rpi_aa_server_is_connected()) return;
    pthread_mutex_lock(&phone_lock);
    if (selected_path[0] && !s_forget_req) {
        snprintf(forget_path,sizeof forget_path,"%s",selected_path);
        atomic_store(&s_forget_req,true);
    }
    pthread_mutex_unlock(&phone_lock);
#endif
}
const char *rpi_aa_forget_feedback(void)
{
    uint32_t until = s_forget_until_ms;
    if (!until || (int32_t)(until - rpi_tick_ms()) <= 0) return NULL;
    switch (s_forget_result) {
    case 1: return "Phone forgotten - forget AAHU on phone too";
    case 2: return "No saved phone found - pair again";
    case 3: return "Tap the phone name to select";
    case 4: return "Could not forget phone - try again";
    default: return NULL;
    }
}
