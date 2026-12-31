#ifndef TEST_SHIM_DASHBOARD_THEME_H
#define TEST_SHIM_DASHBOARD_THEME_H

#include <stdbool.h>
#include "lvgl/lvgl.h"

lv_obj_t *dashboard_theme_active_screen(void);
bool      dashboard_demo_is_active(void);

#endif
