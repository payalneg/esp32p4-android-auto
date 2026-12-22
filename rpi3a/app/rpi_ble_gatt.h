#ifndef RPI_BLE_GATT_H
#define RPI_BLE_GATT_H

#include <stdbool.h>

void rpi_ble_gatt_start(void);
void rpi_ble_gatt_stop(void);
bool rpi_ble_gatt_is_connected(void);

#endif /* RPI_BLE_GATT_H */
