#pragma once
#include <stdbool.h>
#include <dbus/dbus.h>

/* bluetoothd can own its bus name before the UART firmware is loaded. */
static inline bool rpi_ble_powered(DBusConnection *conn)
{
    const char *iface = "org.bluez.Adapter1", *key = "Powered";
    DBusMessage *msg = dbus_message_new_method_call("org.bluez", "/org/bluez/hci0",
                                                    DBUS_INTERFACE_PROPERTIES, "Get");
    if (!msg) return false;
    DBusMessage *reply = NULL;
    if (dbus_message_append_args(msg, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &key,
                                 DBUS_TYPE_INVALID))
        reply = dbus_connection_send_with_reply_and_block(conn, msg, 500, NULL);
    dbus_message_unref(msg);
    if (!reply) return false;
    DBusMessageIter outer, value;
    dbus_bool_t powered = FALSE;
    if (dbus_message_iter_init(reply, &outer) &&
        dbus_message_iter_get_arg_type(&outer) == DBUS_TYPE_VARIANT) {
        dbus_message_iter_recurse(&outer, &value);
        if (dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_BOOLEAN)
            dbus_message_iter_get_basic(&value, &powered);
    }
    dbus_message_unref(reply);
    return powered;
}
