#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* External / large RAM allocator (PSRAM on ESP32, normal heap on Linux). */
void *pal_malloc_ext(size_t size);
void *pal_calloc_ext(size_t n, size_t size);
void *pal_aligned_calloc_dma(size_t alignment, size_t n, size_t size);
void  pal_free(void *ptr);

/* Free bytes remaining in external/large RAM pool. */
size_t pal_free_ext_bytes(void);

/* Available RAM/8-bit heap in bytes; SIZE_MAX when unavailable. */
size_t pal_available_ram_bytes(void);

/* Data cache maintenance for DMA framebuffers (no-op on cache-coherent Linux). */
size_t pal_cache_line_size(void);
void   pal_cache_wb(void *ptr, size_t size);

#ifdef __cplusplus
}
#endif
