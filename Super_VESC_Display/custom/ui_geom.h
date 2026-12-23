#ifndef UI_GEOM_H
#define UI_GEOM_H

/* Screen geometry for the hand-written screens.
 *
 * The GUI Guider screens exist once per panel geometry (Super_VESC_Display at
 * 800x480 for the ESP32-P4 head units, Super_VESC_Display_480 at 480x480 for
 * the ESP32-S3 board). Everything in custom/ — Settings, Statistics, the VESC
 * Tool menu, the LISP editor and panel, PAS and speed setup — is built in C and
 * compiled once for both, so it has to ask the display how wide it is instead
 * of assuming 800.
 *
 * UI_W / UI_H are the live resolution. UI_SX() scales an x coordinate or a
 * width that was measured against the original 800-wide layout, which is what
 * the column anchors in these screens are. Vertical geometry is left alone:
 * both panels are 480 tall.
 *
 * Nothing here is a substitute for looking at the result — a column that only
 * just fitted at 800 px can end up cramped at 480, and that is a design call.
 * The desktop simulator (Super_VESC_Display_480/lvgl-simulator) is the fast way
 * to see it.
 */

#include "lvgl.h"

#define UI_DESIGN_W  800     /* width the code screens were laid out against */

#define UI_W  ((lv_coord_t)lv_disp_get_hor_res(NULL))
#define UI_H  ((lv_coord_t)lv_disp_get_ver_res(NULL))

/* Scale an x / width from the 800-wide design to this screen. */
#define UI_SX(v)  ((lv_coord_t)(((int32_t)(v) * (int32_t)UI_W) / UI_DESIGN_W))

/* True on a panel that is as tall as it is wide (the ESP32-S3 board), where a
 * layout built as a wide strip needs different treatment rather than just
 * narrower columns. */
#define UI_IS_SQUARE  (UI_W == UI_H)

/* True on a panel narrower than the layout was drawn for (480 against 800). */
#define UI_NARROW  (UI_W < UI_DESIGN_W)

/* The text size of a menu row.
 *
 * The hand-written screens were drawn with 24 px labels, which suits the
 * 800-wide panel: a caption, its value and a stepper sit in one row with room
 * between them. The same 24 px on the 480-wide board leaves nothing over — the
 * captions run into the controls, and the ones that don't get shortened or
 * clipped instead. Stepping the whole menu down one size buys back ~17 % of
 * every row's width, which is most of what the narrow panel is short of.
 *
 * Both faces are LVGL built-ins already compiled in (lv_conf.h enables the
 * whole Montserrat range), so this costs no flash. Screens that fit their own
 * font to the space they have — settings_dropdown_fit_font, the wide captions
 * — start from this size and step down from there. */
LV_FONT_DECLARE(lv_font_Orbitron_SemiBold_12)
LV_FONT_DECLARE(lv_font_Orbitron_SemiBold_14)
LV_FONT_DECLARE(lv_font_Orbitron_SemiBold_16)
LV_FONT_DECLARE(lv_font_Orbitron_SemiBold_18)
LV_FONT_DECLARE(lv_font_Orbitron_SemiBold_20)
LV_FONT_DECLARE(lv_font_Orbitron_Bold_26)
LV_FONT_DECLARE(lv_font_Orbitron_Bold_36)

#define UI_FONT_MENU  (UI_W < 640 ? &lv_font_Orbitron_SemiBold_16 : &lv_font_Orbitron_SemiBold_18)
#define UI_FONT_SM    (&lv_font_Orbitron_SemiBold_12)
#define UI_FONT_MD    (&lv_font_Orbitron_SemiBold_14)
#define UI_FONT_LG    (&lv_font_Orbitron_SemiBold_20)

#endif /* UI_GEOM_H */
