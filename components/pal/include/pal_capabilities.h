#pragma once
#include <stdbool.h>
#include <stdint.h>
/* Hardware capabilities are board-profile flags, not transport protocol IDs.
 * Thus local CAN is independent of forwarding a VESC packet to another node. */
#define PAL_CAP_CAN      (1u << 0)
#define PAL_CAP_VESC_USB (1u << 1)
#define PAL_CAP_BLE      (1u << 2)
#define PAL_CAP_WIFI     (1u << 3)
#ifndef PAL_BOARD_HAS_CAN
#define PAL_BOARD_HAS_CAN 1
#endif
#ifndef PAL_BOARD_HAS_VESC_USB
#ifdef RPI3A_PORT
#define PAL_BOARD_HAS_VESC_USB 1
#else
#define PAL_BOARD_HAS_VESC_USB 0
#endif
#endif
#ifndef PAL_BOARD_HAS_BLE
#define PAL_BOARD_HAS_BLE 1
#endif
#ifndef PAL_BOARD_HAS_WIFI
#define PAL_BOARD_HAS_WIFI 1
#endif
static inline uint32_t pal_capabilities(void)
{
    return (PAL_BOARD_HAS_CAN ? PAL_CAP_CAN : 0u) |
           (PAL_BOARD_HAS_VESC_USB ? PAL_CAP_VESC_USB : 0u) |
           (PAL_BOARD_HAS_BLE ? PAL_CAP_BLE : 0u) |
           (PAL_BOARD_HAS_WIFI ? PAL_CAP_WIFI : 0u);
}
static inline bool pal_has_cap(uint32_t cap) { return (pal_capabilities() & cap) != 0; }
static inline bool pal_has_wired_vesc(void) { return pal_has_cap(PAL_CAP_CAN | PAL_CAP_VESC_USB); }
