#pragma once
#include <stdbool.h>
typedef enum {
    PROJECTION_NONE=0, PROJECTION_ANDROID_AUTO=1, PROJECTION_CARPLAY=2
} projection_owner_t;
/* Only one projection may own the display/decoder/touch at a time. */
bool projection_try_acquire(projection_owner_t owner);
bool projection_release(projection_owner_t owner);
projection_owner_t projection_current(void);
