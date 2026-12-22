/*
    Copyright 2026 Super VESC Display

    "SPS HUD" dashboard theme — inspired by the Speed Savage Phantom 4.3"
    motorsport HUD (800x480). Deep OLED black surface, razor-thin 1px borders,
    Orbitron geometric numerals, symmetric twin vertical load bars, four-card
    left/right telemetry columns, regen/fault status banners, and vivid red
    overheat cell alerts.

    Built purely from LVGL 8.4 primitives (no GUI Guider screen required).
    800x480 only; registered under SVD_WIDE_UI in custom.c.
*/

#ifndef THEME_SPS_HUD_H_
#define THEME_SPS_HUD_H_

#ifdef __cplusplus
extern "C" {
#endif

void theme_sps_hud_register(void);

#ifdef __cplusplus
}
#endif

#endif /* THEME_SPS_HUD_H_ */
