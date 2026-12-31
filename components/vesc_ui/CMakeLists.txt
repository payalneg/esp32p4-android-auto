# GUI Guider VESC dashboard, sourced **in-place** from
# <repo>/Super_VESC_Display/{generated,custom}/. There are no copies in
# this component on purpose — when GUI Guider regenerates the project,
# the only sync step needed is "rebuild ESP-IDF". Embed-only patches
# (g_kb_top_layer struct field, ta_event_cb NULL-guard, -Werror fixes,
# VESC_UI_PROFILE-gated timing markers) live in those Super_VESC_Display
# files; they are additive and the desktop simulator keeps building.
#
# LV_REALDEVICE is set below (post-register). It switches settings_wrapper.c
# off SIMULATOR_MODE onto the NVS-backed dev_settings, and enables the
# vesc_limits / vesc_battery_calc include sites in custom.c. Both backends
# are stubbed in components/dev_settings until vesc_app lands.

set(SVD_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../Super_VESC_Display")

# The screens are authored per panel geometry, everything else is shared.
# Super_VESC_Display is the 800x480 project the P4 head units use;
# Super_VESC_Display_480 is the square 480x480 one for the ESP32-S3 board,
# bootstrapped from it by Super_VESC_Display/tools/make_480_project.py. Only
# generated/ differs — custom/ (the hand-written screens and the theme
# framework), the fonts, the images and the import assets are one copy, shared,
# and the widget names are identical in both projects so custom/ and
# theme_generic bind to either without a change.
if("${IDF_TARGET}" STREQUAL "esp32s3")
    set(SVD_SCREENS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../Super_VESC_Display_480")
else()
    set(SVD_SCREENS_ROOT "${SVD_ROOT}")
endif()
if(NOT EXISTS "${SVD_SCREENS_ROOT}/generated/gui_guider.h")
    message(FATAL_ERROR
        "GUI Guider screens not found at ${SVD_SCREENS_ROOT}/generated — "
        "run 'python3 Super_VESC_Display/tools/make_480_project.py' to "
        "bootstrap the 480x480 project.")
endif()

# Pull every generated/custom .c, then drop _grid_480_800x480.c — that's
# a 1.15 MB invisible (bg_img_opa=0) background that doesn't fit the
# factory partition without bloat.
file(GLOB SVD_GENERATED  "${SVD_SCREENS_ROOT}/generated/*.c")
list(FILTER SVD_GENERATED EXCLUDE REGEX ".*_grid_480_800x480\\.c$")
# The "reference" screen is GUI Guider's own widget palette, kept in the project
# as a design reference — nothing creates it (no setup_scr_reference call
# anywhere). It also does not compile against our LVGL 8.4: GUI Guider emitted
# the LVGL 9 forms (lv_animimg_set_src with 4 args, ui->g_kb_top_layer). Drop it
# rather than hand-patch a generated file that the next export would overwrite.
list(FILTER SVD_GENERATED EXCLUDE REGEX ".*setup_scr_reference\\.c$")
# Fonts and images come from the 800x480 project on every board: the 480
# project changes no font size and no image, so a second copy would be ~1.5 MB
# of identical generated C (and GUI Guider's own copies inside that project are
# gitignored for the same reason).
file(GLOB SVD_FONTS      "${SVD_ROOT}/generated/guider_fonts/*.c")
file(GLOB SVD_IMAGES     "${SVD_ROOT}/generated/images/*.c")
list(FILTER SVD_IMAGES   EXCLUDE REGEX ".*_grid_480_800x480\\.c$")
file(GLOB SVD_CUSTOM     "${SVD_ROOT}/custom/*.c")
# The amber and twin-arc dashboards are 800x480-only; the 480x480 S3 build has
# no dashboard_Amber widgets and no room for the wide layouts.
if("${IDF_TARGET}" STREQUAL "esp32s3")
    list(FILTER SVD_CUSTOM EXCLUDE REGEX ".*(theme_dashboard_amber|theme_arc|theme_sps_hud)\\.c$")
endif()

# ── Cockpit Antonio fonts: subsetted from the TTF at build time ──
# GUI Guider exports Antonio with the full ASCII range (95 glyphs) + 60 icons
# at every size — Antonio@200 alone is 1.4 MB of flash, and the firmware only
# renders digits / a few letters. So we DROP the GUI Guider Antonio copies from
# the build and regenerate hard-subset versions into the build dir via
# tools/regen_cockpit_fonts.py. Because the compiled fonts live in the build dir
# and are derived from the .ttf, a GUI Guider "Generate Code" (which overwrites
# generated/guider_fonts/) can never reintroduce the bloated copies here.
# Needs node/npx; when absent the tool copies the committed subsets as fallback
# so CI / clean checkouts still link. Keep COCKPIT_FONT_NAMES in sync with JOBS
# in tools/regen_cockpit_fonts.py.
# The amber dashboard uses DSEG7 for its numeric readouts. Like Antonio, its
# GUI Guider exports are dropped from the build (the filter below) and hard
# subsets are regenerated from import/font/DSEG7Classic-Regular.ttf by
# tools/regen_cockpit_fonts.py; add new sizes in both that JOBS list and
# COCKPIT_FONT_NAMES. DSEG14 is not referenced by any screen and stays out.
list(FILTER SVD_FONTS EXCLUDE REGEX "/lv_font_(Antonio_Regular|DSEG7Classic_Regular|DSEG14Classic_Regular)_[0-9]+\\.c$")

# Antonio@100 went with the Lamborghini / Supermoto concept screens — they were
# its only users. Same route back as the DSEG fonts above: a job in
# regen_cockpit_fonts.py plus the name here.
set(COCKPIT_FONT_NAMES
    lv_font_Antonio_Regular_200
    lv_font_Antonio_Regular_50  lv_font_Antonio_Regular_40
    lv_font_Antonio_Regular_22  lv_font_Antonio_Regular_64
    lv_font_Antonio_Regular_32
    # Amber dashboard's 7-segment numeric readouts (see tools/regen_cockpit_fonts.py).
    lv_font_DSEG7Classic_Regular_20  lv_font_DSEG7Classic_Regular_24
    lv_font_DSEG7Classic_Regular_32  lv_font_DSEG7Classic_Regular_50
    lv_font_DSEG7Classic_Regular_64  lv_font_DSEG7Classic_Regular_120
    lv_font_DSEG7Classic_Regular_140  lv_font_DSEG7Classic_Regular_160)
set(COCKPIT_FONT_DIR "${CMAKE_CURRENT_BINARY_DIR}/cockpit_fonts")
set(COCKPIT_FONT_SRCS "")
foreach(_cf ${COCKPIT_FONT_NAMES})
    list(APPEND COCKPIT_FONT_SRCS "${COCKPIT_FONT_DIR}/${_cf}.c")
endforeach()

# ── Auto-registered dashboard themes ──
# scripts/gen_dashboard_themes.py scans generated/gui_guider.h for screens
# named dashboard_* (a dashboard_ prefix + suffix) and emits a registrar — one
# generic, convention-bound theme each (see custom/theme_generic.{h,c}) — into
# the build dir. So a new GUI Guider dashboard screen shows up in the Settings
# theme dropdown with live VESC data, no hand-written C. The hand-written
# themes (cockpit = base "dashboard", "dashboard_amber") are skipped. The
# producing add_custom_command lives after idf_component_register (below).
set(SVD_GENTHEME_TOOL "${SVD_ROOT}/../scripts/gen_dashboard_themes.py")
set(SVD_GENTHEME_SRC  "${CMAKE_CURRENT_BINARY_DIR}/dashboard_themes_auto.c")
# NOTE: set_source_files_properties(GENERATED) for this lives after
# idf_component_register — it isn't scriptable in the requirements pass.
# The add_custom_command that produces these lives AFTER idf_component_register
# below — add_custom_command is not available in the script-mode pass ESP-IDF
# uses to extract component requirements, and everything before the register
# call runs in that pass too.

idf_component_register(
    SRCS
        ${SVD_GENERATED}
        ${SVD_FONTS}
        ${COCKPIT_FONT_SRCS}
        ${SVD_IMAGES}
        ${SVD_CUSTOM}
        ${SVD_GENTHEME_SRC}
        "vesc_ui.c"
    INCLUDE_DIRS
        "include"
        "${SVD_SCREENS_ROOT}/generated"
        "${SVD_ROOT}/generated"
        "${SVD_ROOT}/custom"
    REQUIRES
        lvgl__lvgl
    PRIV_INCLUDE_DIRS
        "../pal/include"
    PRIV_REQUIRES
          pal
        esp_timer
        esp_partition
        dev_settings
        qr_info
        vesc_config
        vesc_can
        trip_log
)

# Build-time subsetting of the cockpit Antonio fonts (see the comment block
# above the glob). Placed here because add_custom_command is not scriptable and
# must run only in the normal configure pass, after idf_component_register.
set(_regen_tool  "${SVD_ROOT}/tools/regen_cockpit_fonts.py")
set(_antonio_ttf "${SVD_ROOT}/import/font/Antonio-Regular.ttf")
# The IDF venv interpreter, not a bare `python3`/`python`: the former is absent
# on Windows, the latter on stock macOS. ${_py} is the one that exists wherever
# export.sh/export.bat has run.
idf_build_get_property(_py PYTHON)
set_source_files_properties(${COCKPIT_FONT_SRCS} PROPERTIES GENERATED TRUE)
add_custom_command(
    OUTPUT ${COCKPIT_FONT_SRCS}
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${COCKPIT_FONT_DIR}"
    COMMAND "${_py}" "${_regen_tool}"
            --out-dir "${COCKPIT_FONT_DIR}"
            --fallback-from "${SVD_ROOT}/generated/guider_fonts"
    DEPENDS "${_antonio_ttf}" "${_regen_tool}"
    COMMENT "Subsetting cockpit Antonio fonts -> ${COCKPIT_FONT_DIR}"
    VERBATIM)

# Discover dashboard_* screens and emit their generic-theme registrar (see the
# comment block by SVD_GENTHEME_SRC above). Reruns when gui_guider.h changes.
set_source_files_properties(${SVD_GENTHEME_SRC} PROPERTIES GENERATED TRUE)
add_custom_command(
    OUTPUT ${SVD_GENTHEME_SRC}
    COMMAND "${_py}" "${SVD_GENTHEME_TOOL}"
            --header "${SVD_SCREENS_ROOT}/generated/gui_guider.h"
            --out "${SVD_GENTHEME_SRC}"
    DEPENDS "${SVD_SCREENS_ROOT}/generated/gui_guider.h" "${SVD_GENTHEME_TOOL}"
    COMMENT "Discovering dashboard_* screens -> ${SVD_GENTHEME_SRC}"
    VERBATIM)

# LV_REALDEVICE flips settings_wrapper.c from in-RAM SIMULATOR_MODE to the
# real NVS-backed dev_settings backend, and turns on the vesc_limits /
# vesc_battery_calc include sites in custom.c. Stubs in components/dev_settings
# keep the build linkable until the vesc_app backend lands.
target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_REALDEVICE)

# The amber and twin-arc dashboards are 800x480; keep their registration out
# of the 480x480 S3 build (the modules are filtered from SVD_CUSTOM above).
if(NOT "${IDF_TARGET}" STREQUAL "esp32s3")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SVD_WIDE_UI=1)
endif()

# Mirror of main/config.h's ENABLE_WALL_CLOCK — vesc_ui can't include
# main/config.h cleanly, so the flag is duplicated here. Must stay in
# sync. When 0, custom_init hides dashboard_cur_time_label and the
# Time row in Settings is skipped.
target_compile_definitions(${COMPONENT_LIB} PRIVATE ENABLE_WALL_CLOCK=0)

# Generated images use:
#   #if defined(LV_LVGL_H_INCLUDE_SIMPLE)
#   #include "lvgl.h"
#   #else
#   #include "lvgl/lvgl.h"
#   #endif
# IDF's lvgl component exposes "lvgl.h", not "lvgl/lvgl.h".
target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)

# Antonio_Regular_200 (the giant speedometer font) has 32-bit glyph
# offsets and refuses to compile unless this is set — see the #error
# at the bottom of the generated .c. Match main/lv_conf.h here in case
# the build picks up a different lv_conf via global include order.
target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_FONT_FMT_TXT_LARGE=1)

# Per-widget timing markers in setup_scr_dashboard.c used to live behind
# VESC_UI_PROFILE; they were removed from the generated screens, and the flag
# no longer appears anywhere in Super_VESC_Display or components/vesc_ui. The
# option is gone with them — grep before re-adding it.

# The dashboard generated/_grid_480_800x480.c was excluded from the build,
# but gui_guider.h still has LV_IMG_DECLARE(_grid_480_800x480) and the
# original setup_scr_dashboard.c sets it as bg_img with opa=0. Provide a
# tiny stub so the linker is happy — the image is never drawn.
target_sources(${COMPONENT_LIB} PRIVATE "grid_480_stub.c")
