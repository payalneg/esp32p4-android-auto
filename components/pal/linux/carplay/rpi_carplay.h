#pragma once
#include <stdbool.h>
void rpi_carplay_touch(int x,int y,bool down);
/* Optional local, authorised SDK sidecar. Unset VESC_CARPLAY_SOCKET = off. */
void rpi_carplay_start(void);
void rpi_carplay_stop(void);
bool rpi_carplay_is_connected(void);
