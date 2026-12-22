#pragma once
/* RPi 3A+ Linux shim for ESP-IDF esp_log.h */
#include <stdio.h>

typedef enum {
    ESP_LOG_NONE  = 0,
    ESP_LOG_ERROR = 1,
    ESP_LOG_WARN  = 2,
    ESP_LOG_INFO  = 3,
    ESP_LOG_DEBUG = 4,
    ESP_LOG_VERBOSE = 5,
} esp_log_level_t;

#define ESP_LOGE(tag, fmt, ...) fprintf(stderr, "E %s: " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) fprintf(stderr, "W %s: " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) fprintf(stderr, "I %s: " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) do { (void)(tag); } while (0)
#define ESP_LOGV(tag, fmt, ...) do { (void)(tag); } while (0)

#define ESP_LOG_BUFFER_HEXDUMP(tag, buf, len, level) \
    do { (void)(tag); (void)(buf); (void)(len); (void)(level); } while (0)
