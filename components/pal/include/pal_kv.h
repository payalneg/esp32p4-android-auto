#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Simple persistent key-value store (NVS on ESP32, file store on Linux). */
bool pal_kv_get_u8(const char *ns, const char *key, uint8_t *out_val);
bool pal_kv_set_u8(const char *ns, const char *key, uint8_t val);

#ifdef __cplusplus
}
#endif
