#ifndef RPI_VESC_H
#define RPI_VESC_H

#include <stdbool.h>

void rpi_vesc_start(void);
void rpi_vesc_stop(void);
bool rpi_vesc_is_connected(void);

#endif /* RPI_VESC_H */
