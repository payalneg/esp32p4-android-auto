#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* All pointers are valid only for the duration of the synchronous callback. */
typedef void (*pal_cedrus_frame_fn)(void *ctx, const uint8_t *y, const uint8_t *u,
        const uint8_t *v, unsigned ys, unsigned us, unsigned vs, unsigned uv_step,
        unsigned width, unsigned height);
typedef struct pal_cedrus pal_cedrus_t;
pal_cedrus_t *pal_cedrus_create(pal_cedrus_frame_fn frame_fn, void *ctx);
bool pal_cedrus_push(pal_cedrus_t *d, const uint8_t *au, size_t len);
void pal_cedrus_destroy(pal_cedrus_t *d);
