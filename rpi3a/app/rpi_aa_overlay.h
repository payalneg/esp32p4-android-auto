#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Draw the exact ESP32-P4 Android Auto bottom-bar HUD overlay (speed + unit +
 * cruise icon on the left, battery icon + % on the right, 1px black halo)
 * plus the optional top-swipe action bar ("Dashboard" / "Disconnect AA")
 * directly onto the 800x480 32bpp XRGB8888 framebuffer. */
void rpi_aa_overlay_draw(uint8_t *fb, uint32_t fb_w, uint32_t fb_h, uint32_t stride);

/* Top-swipe action bar controls (shown on top-edge swipe down in AA mode). */
void rpi_aa_overlay_show_bar(uint32_t duration_ms);
void rpi_aa_overlay_hide_bar(void);
bool rpi_aa_overlay_bar_visible(void);
bool rpi_aa_overlay_dim_drag(int x, int y, bool begin);
/* Toggle bottom speed/battery HUD visibility in AA mode (default: enabled). */
bool rpi_aa_overlay_hud_enabled(void);
bool rpi_aa_overlay_toggle_hud(void);
/* Hit-test a tap when the bar is visible: 1=Dashboard, 2=Disconnect AA, 3=HUD toggle, 0=outside. */
int  rpi_aa_overlay_bar_hit(uint16_t x, uint16_t y);

/* Caller serializes draw/present/restore. Save only touched 32-pixel runs. */
typedef struct {
    bool portrait;
    uint32_t mask[375];          /* 375 * 32 = 12000 blocks of 32 px = 800*480 */
    uint32_t saved[800 * 480];
} aa_overlay_backup_t;
void rpi_aa_overlay_save_draw(uint32_t *pixels, aa_overlay_backup_t *backup);
void rpi_aa_overlay_restore(uint32_t *pixels, const aa_overlay_backup_t *backup);
