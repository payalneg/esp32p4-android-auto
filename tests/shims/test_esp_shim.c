#include "test_esp_shim.h"
#include "nvs.h"

#include <string.h>

/* ---- Monotonic test clock ---- */
static uint32_t s_clock_ms = 1000;

void test_clock_set_ms(uint32_t ms)
{
    s_clock_ms = ms;
}

void test_clock_advance_ms(uint32_t delta_ms)
{
    s_clock_ms += delta_ms;
}

uint32_t test_clock_get_ms(void)
{
    return s_clock_ms;
}

uint32_t rpi_tick_ms(void)
{
    return s_clock_ms;
}

uint32_t lv_tick_get(void)
{
    return s_clock_ms;
}

/* ---- In-memory NVS store ---- */
#define MAX_NVS_ENTRIES 128
#define MAX_NVS_NS      16

typedef struct {
    bool     used;
    char     ns[32];
    char     key[32];
    uint8_t  data[64];
    size_t   len;
} nvs_entry_t;

static nvs_entry_t s_entries[MAX_NVS_ENTRIES];
static char        s_ns_table[MAX_NVS_NS][32];
static uint32_t    s_ns_count = 0;

void test_nvs_reset(void)
{
    memset(s_entries, 0, sizeof(s_entries));
    memset(s_ns_table, 0, sizeof(s_ns_table));
    s_ns_count = 0;
}

static int find_or_add_ns(const char *ns, bool create)
{
    for (uint32_t i = 0; i < s_ns_count; i++) {
        if (strcmp(s_ns_table[i], ns) == 0) return (int)(i + 1);
    }
    if (!create || s_ns_count >= MAX_NVS_NS) return 0;
    strncpy(s_ns_table[s_ns_count], ns, sizeof(s_ns_table[0]) - 1);
    s_ns_count++;
    return (int)s_ns_count;
}

static const char *ns_for_handle(nvs_handle_t h)
{
    if (h == 0 || h > s_ns_count) return NULL;
    return s_ns_table[h - 1];
}

static nvs_entry_t *find_entry(const char *ns, const char *key, bool create)
{
    for (int i = 0; i < MAX_NVS_ENTRIES; i++) {
        if (s_entries[i].used &&
            strcmp(s_entries[i].ns, ns) == 0 &&
            strcmp(s_entries[i].key, key) == 0) {
            return &s_entries[i];
        }
    }
    if (!create) return NULL;
    for (int i = 0; i < MAX_NVS_ENTRIES; i++) {
        if (!s_entries[i].used) {
            s_entries[i].used = true;
            strncpy(s_entries[i].ns, ns, sizeof(s_entries[i].ns) - 1);
            strncpy(s_entries[i].key, key, sizeof(s_entries[i].key) - 1);
            s_entries[i].len = 0;
            return &s_entries[i];
        }
    }
    return NULL;
}

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *out_handle)
{
    if (!ns || !out_handle) return ESP_ERR_INVALID_ARG;
    int h = find_or_add_ns(ns, mode == NVS_READWRITE);
    if (h == 0) return ESP_ERR_NVS_NOT_FOUND;
    *out_handle = (nvs_handle_t)h;
    return ESP_OK;
}

void nvs_close(nvs_handle_t handle) { (void)handle; }
esp_err_t nvs_commit(nvs_handle_t handle) { (void)handle; return ESP_OK; }

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    const char *ns = ns_for_handle(handle);
    if (!ns || !key) return ESP_ERR_INVALID_ARG;
    nvs_entry_t *e = find_entry(ns, key, false);
    if (!e) return ESP_ERR_NVS_NOT_FOUND;
    e->used = false;
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *length)
{
    const char *ns = ns_for_handle(h);
    if (!ns || !key || !length) return ESP_ERR_INVALID_ARG;
    nvs_entry_t *e = find_entry(ns, key, false);
    if (!e) return ESP_ERR_NVS_NOT_FOUND;
    if (out) {
        size_t n = (*length < e->len) ? *length : e->len;
        memcpy(out, e->data, n);
    }
    *length = e->len;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *val, size_t length)
{
    const char *ns = ns_for_handle(h);
    if (!ns || !key || !val || length > sizeof(s_entries[0].data)) return ESP_ERR_INVALID_ARG;
    nvs_entry_t *e = find_entry(ns, key, true);
    if (!e) return ESP_ERR_NO_MEM;
    memcpy(e->data, val, length);
    e->len = length;
    return ESP_OK;
}

esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *out)
{
    size_t sz = sizeof(*out);
    return nvs_get_blob(h, key, out, &sz);
}

esp_err_t nvs_get_u16(nvs_handle_t h, const char *key, uint16_t *out)
{
    size_t sz = sizeof(*out);
    return nvs_get_blob(h, key, out, &sz);
}

esp_err_t nvs_get_u32(nvs_handle_t h, const char *key, uint32_t *out)
{
    size_t sz = sizeof(*out);
    return nvs_get_blob(h, key, out, &sz);
}

esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t val)
{
    return nvs_set_blob(h, key, &val, sizeof(val));
}

esp_err_t nvs_set_u16(nvs_handle_t h, const char *key, uint16_t val)
{
    return nvs_set_blob(h, key, &val, sizeof(val));
}

esp_err_t nvs_set_u32(nvs_handle_t h, const char *key, uint32_t val)
{
    return nvs_set_blob(h, key, &val, sizeof(val));
}
