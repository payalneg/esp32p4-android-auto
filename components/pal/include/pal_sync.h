#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pal_mutex *pal_mutex_t;

pal_mutex_t pal_mutex_create(void);
void        pal_mutex_destroy(pal_mutex_t m);
bool        pal_mutex_lock(pal_mutex_t m);
bool        pal_mutex_trylock(pal_mutex_t m);
bool        pal_mutex_lock_timeout(pal_mutex_t m, uint32_t timeout_ms);
void        pal_mutex_unlock(pal_mutex_t m);

#ifdef __cplusplus
}
#endif
