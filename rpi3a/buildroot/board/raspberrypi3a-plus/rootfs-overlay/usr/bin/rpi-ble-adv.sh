#!/bin/sh
(
    sleep 1
    echo "advertise.name SuperVESC-AA"
    echo "advertise.discoverable on"
    echo "advertise peripheral"
    while true; do sleep 3600; done
) | /usr/bin/bluetoothctl
