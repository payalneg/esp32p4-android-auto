#!/bin/sh
# Registers the exact SuperVESCDisplay BLE GATT services (NUS + Notif Bridge)
# and BLE peripheral advertisement via BlueZ bluetoothctl.
(
    sleep 1
    echo "menu gatt"
    # 1. Nordic UART Service (VESC Tool / telemetry bridge)
    echo "register-service 6e400001-b5a3-f393-e0a9-e50e24dcca9e"
    echo "yes"
    echo "register-characteristic 6e400002-b5a3-f393-e0a9-e50e24dcca9e write,write-without-response"
    echo "0x00"
    echo "register-characteristic 6e400003-b5a3-f393-e0a9-e50e24dcca9e notify"
    echo "0x00"

    # 2. Notif Bridge Service (VESC Display Bridge / Navigator / Files / OTA / Battery)
    echo "register-service 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0001"
    echo "yes"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0002 write,write-without-response"
    echo "0x00"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0003 notify"
    echo "0x00"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0004 read,notify"
    echo "0x00"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0005 write"
    echo "0x00"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0006 read,write,notify"
    echo "0x00"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0007 write,notify"
    echo "0x00"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0008 write-without-response"
    echo "0x00"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0009 write,notify"
    echo "0x00"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000a write-without-response,notify"
    echo "0x00"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000b write,notify"
    echo "0x00"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000c write-without-response"
    echo "0x00"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000d read,notify"
    echo "0x00"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e000e write,notify"
    echo "0x00"
    echo "register-characteristic 7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0020 read,write"
    echo "0x00"

    echo "register-application"
    echo "back"

    # 3. BLE Peripheral Advertisement (matches main/ble_host.c)
    echo "advertise.uuids 6e400001-b5a3-f393-e0a9-e50e24dcca9e"
    echo "advertise.name SuperVESCDisplay"
    echo "advertise.discoverable on"
    echo "advertise peripheral"

    while true; do sleep 3600; done
) | /usr/bin/bluetoothctl
