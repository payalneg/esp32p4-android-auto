#define _DEFAULT_SOURCE
#include "rpi_ble_gatt.h"
#include "custom.h"
#include "lvgl/lvgl.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef RPI_HAVE_DBUS
#include <dbus/dbus.h>
#endif

static pthread_mutex_t s_ui_mtx = PTHREAD_MUTEX_INITIALIZER;
static volatile bool   s_running = false;
static bool            s_connected = false;
static bool            s_connected_dirty = true;
static char            s_music_text[160];
static bool            s_music_dirty = false;
static char            s_nav_text[160];
static bool            s_nav_dirty = false;

static void set_connected(bool on)
{
    pthread_mutex_lock(&s_ui_mtx);
    if (s_connected != on) {
        s_connected = on;
        s_connected_dirty = true;
        if (!on) {
            s_music_text[0] = '\0';
            s_music_dirty = true;
        }
        fprintf(stderr, "rpi_ble: connection state -> %s\n", on ? "CONNECTED" : "DISCONNECTED");
    }
    pthread_mutex_unlock(&s_ui_mtx);
}

static void set_music(const char *txt)
{
    pthread_mutex_lock(&s_ui_mtx);
    snprintf(s_music_text, sizeof(s_music_text), "%s", txt ? txt : "");
    s_music_dirty = true;
    pthread_mutex_unlock(&s_ui_mtx);
}

static void ui_ble_timer_cb(lv_timer_t *t)
{
    (void)t;
    bool conn_dirty = false, conn_val = false;
    bool music_dirty = false;
    char music_buf[160];
    bool nav_dirty = false;
    char nav_buf[160];

    pthread_mutex_lock(&s_ui_mtx);
    if (s_connected_dirty) {
        conn_dirty = true;
        conn_val = s_connected;
        s_connected_dirty = false;
    }
    if (s_music_dirty) {
        music_dirty = true;
        snprintf(music_buf, sizeof(music_buf), "%s", s_music_text);
        s_music_dirty = false;
    }
    if (s_nav_dirty) {
        nav_dirty = true;
        snprintf(nav_buf, sizeof(nav_buf), "%s", s_nav_text);
        s_nav_dirty = false;
    }
    pthread_mutex_unlock(&s_ui_mtx);

    if (conn_dirty) {
        update_ble_status(conn_val);
    }
    if (music_dirty) {
        update_music_text(music_buf);
    }
    if (nav_dirty) {
        update_navigation_text(nav_buf);
    }
}

#ifdef RPI_HAVE_DBUS

/* ---------- Notif Bridge chunk reassembly & TLV parser (matches main/notif_bridge.c) ---------- */
#define CHUNK_HDR_LEN   8
#define CHUNK_FLAG_START 0x01
#define CHUNK_FLAG_END   0x02
#define PDU_TYPE_NOTIF  1
#define PDU_TYPE_MEDIA  2
#define REASM_MAX_BODY  65536

static uint8_t  s_reasm_buf[REASM_MAX_BODY];
static uint8_t  s_reasm_type = 0;
static uint16_t s_reasm_seq = 0;
static uint32_t s_reasm_expected = 0;
static uint32_t s_reasm_got = 0;
static bool     s_reasm_active = false;

static uint16_t rd_u16_le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void copy_tlv_str(char *dst, size_t dst_sz, const uint8_t *src, uint32_t len)
{
    if (dst_sz == 0) return;
    size_t n = len < (dst_sz - 1) ? len : (dst_sz - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void handle_media_pdu(const uint8_t *body, uint32_t total)
{
    char title[96] = {0};
    char artist[96] = {0};
    uint32_t off = 0;
    while (off + 5 <= total) {
        uint8_t tag = body[off];
        uint32_t len = rd_u32_le(body + off + 1);
        off += 5;
        if (len > total - off) break;
        if (tag == 1) copy_tlv_str(title, sizeof(title), body + off, len);
        else if (tag == 2) copy_tlv_str(artist, sizeof(artist), body + off, len);
        off += len;
    }
    char combined[160];
    if (title[0] && artist[0]) {
        snprintf(combined, sizeof(combined), "%s — %s", title, artist);
    } else if (title[0]) {
        snprintf(combined, sizeof(combined), "%s", title);
    } else {
        combined[0] = '\0';
    }
    fprintf(stderr, "rpi_ble: media \"%s\"\n", combined);
    set_music(combined);
}

static void handle_notif_pdu(const uint8_t *body, uint32_t total)
{
    char app[64] = {0}, title[96] = {0}, text[128] = {0};
    uint32_t off = 0;
    while (off + 5 <= total) {
        uint8_t tag = body[off];
        uint32_t len = rd_u32_le(body + off + 1);
        off += 5;
        if (len > total - off) break;
        if (tag == 1) copy_tlv_str(app, sizeof(app), body + off, len);
        else if (tag == 2) copy_tlv_str(title, sizeof(title), body + off, len);
        else if (tag == 3) copy_tlv_str(text, sizeof(text), body + off, len);
        off += len;
    }
    fprintf(stderr, "rpi_ble: notif [%s] %s: %s\n", app, title, text);
}

static void feed_nb_in(const uint8_t *chunk, size_t chunk_len)
{
    set_connected(true);
    if (chunk_len < CHUNK_HDR_LEN) return;

    uint8_t  type  = chunk[0];
    uint8_t  flags = chunk[1];
    uint16_t seq   = rd_u16_le(chunk + 2);
    uint32_t total = rd_u32_le(chunk + 4);
    const uint8_t *payload = chunk + CHUNK_HDR_LEN;
    size_t plen = chunk_len - CHUNK_HDR_LEN;

    if (flags & CHUNK_FLAG_START) {
        if (total > REASM_MAX_BODY) {
            s_reasm_active = false;
            return;
        }
        s_reasm_type     = type;
        s_reasm_seq      = seq;
        s_reasm_expected = total;
        s_reasm_got      = 0;
        s_reasm_active   = true;
    } else if (!s_reasm_active || s_reasm_type != type || s_reasm_seq != seq) {
        s_reasm_active = false;
        return;
    }

    if (s_reasm_got + plen > REASM_MAX_BODY) {
        s_reasm_active = false;
        return;
    }
    memcpy(s_reasm_buf + s_reasm_got, payload, plen);
    s_reasm_got += (uint32_t)plen;

    if (!(flags & CHUNK_FLAG_END)) return;

    if (type == PDU_TYPE_MEDIA) {
        handle_media_pdu(s_reasm_buf, s_reasm_got);
    } else if (type == PDU_TYPE_NOTIF) {
        handle_notif_pdu(s_reasm_buf, s_reasm_got);
    } else {
        fprintf(stderr, "rpi_ble: NB_IN PDU type=%u len=%u\n", type, s_reasm_got);
    }
    s_reasm_active = false;
}

/* ---------- GATT Table Definition ---------- */
typedef struct {
    const char *path;
    const char *svc_path;
    const char *uuid;
    const char *flags[4];
} gatt_chr_def_t;

typedef struct {
    const char *path;
    const char *uuid;
} gatt_svc_def_t;

#define APP_ROOT "/com/supervesc/gatt"
#define ADV_PATH "/com/supervesc/adv0"

static const gatt_svc_def_t s_services[] = {
    { APP_ROOT "/svc0", "6e400001-b5a3-f393-e0a9-e50e24dcca9e" }, /* NUS */
    { APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0001" }, /* Notif Bridge */
};

static const gatt_chr_def_t s_chars[] = {
    /* NUS */
    { APP_ROOT "/svc0/chr0", APP_ROOT "/svc0", "6e400002-b5a3-f393-e0a9-e50e24dcca9e", { "write", "write-without-response", NULL } },
    { APP_ROOT "/svc0/chr1", APP_ROOT "/svc0", "6e400003-b5a3-f393-e0a9-e50e24dcca9e", { "notify", NULL } },
    /* Notif Bridge */
    { APP_ROOT "/svc1/chr0",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0002", { "write", "write-without-response", NULL } },
    { APP_ROOT "/svc1/chr1",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0003", { "notify", NULL } },
    { APP_ROOT "/svc1/chr2",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0004", { "read", "notify", NULL } },
    { APP_ROOT "/svc1/chr3",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0005", { "write", NULL } },
    { APP_ROOT "/svc1/chr4",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0006", { "read", "write", "notify", NULL } },
    { APP_ROOT "/svc1/chr5",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0007", { "write", "notify", NULL } },
    { APP_ROOT "/svc1/chr6",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0008", { "write-without-response", NULL } },
    { APP_ROOT "/svc1/chr7",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0009", { "write", "notify", NULL } },
    { APP_ROOT "/svc1/chr8",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000a", { "write-without-response", "notify", NULL } },
    { APP_ROOT "/svc1/chr9",  APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000b", { "write", "notify", NULL } },
    { APP_ROOT "/svc1/chr10", APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000c", { "write-without-response", NULL } },
    { APP_ROOT "/svc1/chr11", APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000d", { "read", "notify", NULL } },
    { APP_ROOT "/svc1/chr12", APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000e", { "write", "notify", NULL } },
    { APP_ROOT "/svc1/chr13", APP_ROOT "/svc1", "7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0020", { "read", "write", NULL } },
};

/* ---------- D-Bus Helpers ---------- */
static void append_dict_string(DBusMessageIter *dict, const char *key, const char *val)
{
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &val);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void append_dict_objpath(DBusMessageIter *dict, const char *key, const char *path)
{
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "o", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_OBJECT_PATH, &path);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void append_dict_bool(DBusMessageIter *dict, const char *key, dbus_bool_t val)
{
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &val);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void append_dict_str_array(DBusMessageIter *dict, const char *key, const char *const *arr)
{
    DBusMessageIter entry, var, array;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "as", &var);
    dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "s", &array);
    for (int i = 0; arr[i] != NULL; i++) {
        dbus_message_iter_append_basic(&array, DBUS_TYPE_STRING, &arr[i]);
    }
    dbus_message_iter_close_container(&var, &array);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void append_service_props(DBusMessageIter *props, const gatt_svc_def_t *s)
{
    append_dict_string(props, "UUID", s->uuid);
    append_dict_bool(props, "Primary", TRUE);
}

static void append_char_props(DBusMessageIter *props, const gatt_chr_def_t *c)
{
    append_dict_string(props, "UUID", c->uuid);
    append_dict_objpath(props, "Service", c->svc_path);
    append_dict_str_array(props, "Flags", c->flags);
}

static void append_adv_props(DBusMessageIter *props)
{
    static const char *const uuids[] = { "6e400001-b5a3-f393-e0a9-e50e24dcca9e", NULL };
    append_dict_string(props, "Type", "peripheral");
    append_dict_str_array(props, "ServiceUUIDs", uuids);
    append_dict_string(props, "LocalName", "SuperVESCDisplay");
    append_dict_bool(props, "Discoverable", TRUE);
}

static DBusHandlerResult on_dbus_message(DBusConnection *conn, DBusMessage *msg, void *user_data)
{
    (void)user_data;

    /* 1. Track BlueZ Device1 Connected property changes */
    if (dbus_message_is_signal(msg, "org.freedesktop.DBus.Properties", "PropertiesChanged")) {
        DBusMessageIter it;
        if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
            const char *iface = NULL;
            dbus_message_iter_get_basic(&it, &iface);
            if (iface && strcmp(iface, "org.bluez.Device1") == 0 && dbus_message_iter_next(&it)) {
                DBusMessageIter dict;
                dbus_message_iter_recurse(&it, &dict);
                while (dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY) {
                    DBusMessageIter entry, var;
                    dbus_message_iter_recurse(&dict, &entry);
                    const char *k = NULL;
                    dbus_message_iter_get_basic(&entry, &k);
                    if (k && strcmp(k, "Connected") == 0 && dbus_message_iter_next(&entry)) {
                        dbus_message_iter_recurse(&entry, &var);
                        if (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_BOOLEAN) {
                            dbus_bool_t val = FALSE;
                            dbus_message_iter_get_basic(&var, &val);
                            set_connected(val != FALSE);
                        }
                    }
                    dbus_message_iter_next(&dict);
                }
            }
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    const char *path = dbus_message_get_path(msg);
    if (!path) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    /* 2. ObjectManager.GetManagedObjects for GattManager1.RegisterApplication */
    if (strcmp(path, APP_ROOT) == 0 &&
        dbus_message_is_method_call(msg, "org.freedesktop.DBus.ObjectManager", "GetManagedObjects")) {
        DBusMessage *reply = dbus_message_new_method_return(msg);
        DBusMessageIter root, objs;
        dbus_message_iter_init_append(reply, &root);
        dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "{oa{sa{sv}}}", &objs);

        for (size_t i = 0; i < sizeof(s_services) / sizeof(s_services[0]); i++) {
            DBusMessageIter obj_e, ifaces, if_e, props;
            const char *ifname = "org.bluez.GattService1";
            dbus_message_iter_open_container(&objs, DBUS_TYPE_DICT_ENTRY, NULL, &obj_e);
            dbus_message_iter_append_basic(&obj_e, DBUS_TYPE_OBJECT_PATH, &s_services[i].path);
            dbus_message_iter_open_container(&obj_e, DBUS_TYPE_ARRAY, "{sa{sv}}", &ifaces);
            dbus_message_iter_open_container(&ifaces, DBUS_TYPE_DICT_ENTRY, NULL, &if_e);
            dbus_message_iter_append_basic(&if_e, DBUS_TYPE_STRING, &ifname);
            dbus_message_iter_open_container(&if_e, DBUS_TYPE_ARRAY, "{sv}", &props);
            append_service_props(&props, &s_services[i]);
            dbus_message_iter_close_container(&if_e, &props);
            dbus_message_iter_close_container(&ifaces, &if_e);
            dbus_message_iter_close_container(&obj_e, &ifaces);
            dbus_message_iter_close_container(&objs, &obj_e);
        }

        for (size_t i = 0; i < sizeof(s_chars) / sizeof(s_chars[0]); i++) {
            DBusMessageIter obj_e, ifaces, if_e, props;
            const char *ifname = "org.bluez.GattCharacteristic1";
            dbus_message_iter_open_container(&objs, DBUS_TYPE_DICT_ENTRY, NULL, &obj_e);
            dbus_message_iter_append_basic(&obj_e, DBUS_TYPE_OBJECT_PATH, &s_chars[i].path);
            dbus_message_iter_open_container(&obj_e, DBUS_TYPE_ARRAY, "{sa{sv}}", &ifaces);
            dbus_message_iter_open_container(&ifaces, DBUS_TYPE_DICT_ENTRY, NULL, &if_e);
            dbus_message_iter_append_basic(&if_e, DBUS_TYPE_STRING, &ifname);
            dbus_message_iter_open_container(&if_e, DBUS_TYPE_ARRAY, "{sv}", &props);
            append_char_props(&props, &s_chars[i]);
            dbus_message_iter_close_container(&if_e, &props);
            dbus_message_iter_close_container(&ifaces, &if_e);
            dbus_message_iter_close_container(&obj_e, &ifaces);
            dbus_message_iter_close_container(&objs, &obj_e);
        }

        dbus_message_iter_close_container(&root, &objs);
        dbus_connection_send(conn, reply, NULL);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    /* 3. LEAdvertisement1 properties & Release */
    if (strcmp(path, ADV_PATH) == 0) {
        if (dbus_message_is_method_call(msg, "org.freedesktop.DBus.Properties", "GetAll")) {
            DBusMessage *reply = dbus_message_new_method_return(msg);
            DBusMessageIter root, props;
            dbus_message_iter_init_append(reply, &root);
            dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "{sv}", &props);
            append_adv_props(&props);
            dbus_message_iter_close_container(&root, &props);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_method_call(msg, "org.bluez.LEAdvertisement1", "Release")) {
            DBusMessage *reply = dbus_message_new_method_return(msg);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
    }

    /* 4. GattCharacteristic1 WriteValue / ReadValue / StartNotify / StopNotify */
    if (strncmp(path, APP_ROOT "/svc", strlen(APP_ROOT "/svc")) == 0) {
        if (dbus_message_is_method_call(msg, "org.bluez.GattCharacteristic1", "WriteValue")) {
            DBusMessageIter it, arr;
            if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
                const uint8_t *bytes = NULL;
                int n = 0;
                dbus_message_iter_recurse(&it, &arr);
                dbus_message_iter_get_fixed_array(&arr, &bytes, &n);
                set_connected(true);
                if (bytes && n > 0) {
                    if (strcmp(path, APP_ROOT "/svc1/chr0") == 0) {
                        feed_nb_in(bytes, (size_t)n);
                    } else {
                        fprintf(stderr, "rpi_ble: WriteValue %s len=%d\n", path, n);
                    }
                }
            }
            DBusMessage *reply = dbus_message_new_method_return(msg);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_method_call(msg, "org.bluez.GattCharacteristic1", "ReadValue")) {
            DBusMessage *reply = dbus_message_new_method_return(msg);
            DBusMessageIter root, arr;
            uint8_t zero = 0;
            const uint8_t *ptr = &zero;
            dbus_message_iter_init_append(reply, &root);
            dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "y", &arr);
            dbus_message_iter_append_fixed_array(&arr, DBUS_TYPE_BYTE, &ptr, 1);
            dbus_message_iter_close_container(&root, &arr);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_method_call(msg, "org.bluez.GattCharacteristic1", "StartNotify")) {
            set_connected(true);
            DBusMessage *reply = dbus_message_new_method_return(msg);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_method_call(msg, "org.bluez.GattCharacteristic1", "StopNotify")) {
            DBusMessage *reply = dbus_message_new_method_return(msg);
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
    }

    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static bool call_register_with_path(DBusConnection *conn, const char *iface,
                                    const char *method, const char *obj_path)
{
    DBusMessage *msg = dbus_message_new_method_call("org.bluez", "/org/bluez/hci0", iface, method);
    if (!msg) return false;

    DBusMessageIter it, opts;
    dbus_message_iter_init_append(msg, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &obj_path);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &opts);
    dbus_message_iter_close_container(&it, &opts);

    DBusPendingCall *pending = NULL;
    if (!dbus_connection_send_with_reply(conn, msg, &pending, 5000) || !pending) {
        dbus_message_unref(msg);
        return false;
    }
    dbus_connection_flush(conn);
    dbus_message_unref(msg);

    /* Pump the D-Bus loop while waiting so BlueZ's GetManagedObjects / GetAll callbacks execute! */
    for (int i = 0; i < 100 && s_running && !dbus_pending_call_get_completed(pending); i++) {
        dbus_connection_read_write_dispatch(conn, 50);
    }

    bool ok = false;
    if (dbus_pending_call_get_completed(pending)) {
        DBusMessage *reply = dbus_pending_call_steal_reply(pending);
        if (reply) {
            if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_ERROR) {
                const char *emsg = NULL;
                dbus_message_get_args(reply, NULL, DBUS_TYPE_STRING, &emsg, DBUS_TYPE_INVALID);
                fprintf(stderr, "rpi_ble: %s.%s failed: %s\n", iface, method, emsg ? emsg : "error");
            } else {
                ok = true;
            }
            dbus_message_unref(reply);
        }
    }
    dbus_pending_call_unref(pending);
    return ok;
}

static pthread_t s_tid;
static bool      s_started = false;

static void *dbus_ble_thread(void *arg)
{
    (void)arg;
    DBusError err;
    dbus_error_init(&err);

    DBusConnection *conn = NULL;
    while (s_running && !conn) {
        conn = dbus_bus_get(DBUS_BUS_SYSTEM, &err);
        if (dbus_error_is_set(&err)) {
            dbus_error_free(&err);
            usleep(1000000);
        }
    }
    if (!conn) return NULL;

    dbus_connection_add_filter(conn, on_dbus_message, NULL, NULL);
    dbus_bus_add_match(conn,
        "type='signal',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',arg0='org.bluez.Device1'",
        &err);
    if (dbus_error_is_set(&err)) dbus_error_free(&err);

    /* Wait until /org/bluez/hci0 is configured & ready, then register GATT + Advertisement */
    bool gatt_ok = false, adv_ok = false;
    while (s_running && (!gatt_ok || !adv_ok)) {
        if (!gatt_ok) {
            gatt_ok = call_register_with_path(conn, "org.bluez.GattManager1", "RegisterApplication", APP_ROOT);
            if (gatt_ok) fprintf(stderr, "rpi_ble: GATT application registered (NUS + Notif Bridge)\n");
        }
        if (gatt_ok && !adv_ok) {
            adv_ok = call_register_with_path(conn, "org.bluez.LEAdvertisingManager1", "RegisterAdvertisement", ADV_PATH);
            if (adv_ok) fprintf(stderr, "rpi_ble: BLE advertisement registered (SuperVESCDisplay + NUS)\n");
        }
        if (!gatt_ok || !adv_ok) {
            for (int i = 0; i < 20 && s_running; i++) {
                dbus_connection_read_write_dispatch(conn, 100);
            }
        }
    }

    while (s_running) {
        dbus_connection_read_write_dispatch(conn, 100);
    }

    return NULL;
}
#endif /* RPI_HAVE_DBUS */

void rpi_ble_gatt_start(void)
{
    if (s_running) return;
    s_running = true;
    lv_timer_create(ui_ble_timer_cb, 100, NULL);

#ifdef RPI_HAVE_DBUS
    if (pthread_create(&s_tid, NULL, dbus_ble_thread, NULL) == 0) {
        s_started = true;
    }
#else
    fprintf(stderr, "rpi_ble: built without libdbus-1\n");
#endif
}

void rpi_ble_gatt_stop(void)
{
    if (!s_running) return;
    s_running = false;
#ifdef RPI_HAVE_DBUS
    if (s_started) {
        pthread_join(s_tid, NULL);
        s_started = false;
    }
#endif
}

bool rpi_ble_gatt_is_connected(void)
{
    return s_connected;
}
