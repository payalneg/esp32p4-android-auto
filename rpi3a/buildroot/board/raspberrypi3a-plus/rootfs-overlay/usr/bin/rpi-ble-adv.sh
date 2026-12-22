#!/bin/sh
(
    sleep 1
    echo "advertise.uuids 6e400001-b5a3-f393-e0a9-e50e24dcca9e"
    echo "advertise.name SuperVESCDisplay"
    echo "advertise.discoverable on"
    echo "advertise peripheral"
    while true; do sleep 3600; done
) | /usr/bin/bluetoothctl
