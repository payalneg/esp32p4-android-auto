#pragma once

#include <stdint.h>

/* Draw the exact ESP32-P4 Android Auto bottom-bar HUD overlay (speed + unit +
 * cruise icon on the left, battery icon + % on the right, 1px black halo)
 * directly onto the 800x480 32bpp XRGB8888 framebuffer. */
void rpi_aa_overlay_draw(uint8_t *fb, uint32_t fb_w, uint32_t fb_h, uint32_t stride);
