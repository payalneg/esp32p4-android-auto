set(PAL_PRIV_REQUIRES "")
if("${IDF_TARGET}" STREQUAL "esp32s3")
    list(APPEND PAL_PRIV_REQUIRES esp32_s3_touch_lcd_4)
else()
    list(APPEND PAL_PRIV_REQUIRES esp32_p4_wifi6_touch_lcd_4_3)
endif()

idf_component_register(
    SRCS "esp32/pal_esp32.c"
    INCLUDE_DIRS "include"
    REQUIRES freertos esp_timer nvs_flash esp_mm
    PRIV_REQUIRES ${PAL_PRIV_REQUIRES}
)
