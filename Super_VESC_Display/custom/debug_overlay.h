#pragma once
#include <stdbool.h>
#include <stdint.h>
#define DEBUG_OVERLAY_X 6
#define DEBUG_OVERLAY_Y 6
#define DEBUG_OVERLAY_W 132
#define DEBUG_OVERLAY_H 42
#define DEBUG_OVERLAY_PAD 5
#define DEBUG_OVERLAY_ALPHA 170
#define DEBUG_OVERLAY_LINE_LEN 24
void debug_overlay_init(void);
void debug_overlay_note_ui_frame(void);
void debug_overlay_note_video_frame(void);
/* Called by the serialized video compositor; returns false if switched off. */
bool debug_overlay_video_text(char fps[DEBUG_OVERLAY_LINE_LEN], char ram[DEBUG_OVERLAY_LINE_LEN]);
