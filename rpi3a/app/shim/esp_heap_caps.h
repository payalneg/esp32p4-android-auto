#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MALLOC_CAP_SPIRAM   (1U << 0)
#define MALLOC_CAP_INTERNAL (1U << 1)
#define MALLOC_CAP_DMA      (1U << 2)
#define MALLOC_CAP_8BIT     (1U << 3)
#define MALLOC_CAP_DEFAULT  (1U << 4)

static inline void *heap_caps_malloc(size_t size, uint32_t caps)
{
    (void)caps;
    return malloc(size);
}

static inline void *heap_caps_calloc(size_t n, size_t size, uint32_t caps)
{
    (void)caps;
    return calloc(n, size);
}

static inline void *heap_caps_aligned_calloc(size_t alignment, size_t n, size_t size, uint32_t caps)
{
    (void)caps;
    if (alignment < sizeof(void *)) alignment = sizeof(void *);
    size_t total = n * size;
    void *ptr = NULL;
    if (posix_memalign(&ptr, alignment, total ? total : alignment) != 0) return NULL;
    memset(ptr, 0, total);
    return ptr;
}

static inline void *heap_caps_realloc(void *ptr, size_t size, uint32_t caps)
{
    (void)caps;
    return realloc(ptr, size);
}

static inline void heap_caps_free(void *ptr)
{
    free(ptr);
}

static inline size_t heap_caps_get_free_size(uint32_t caps)
{
    (void)caps;
    return 128U * 1024U * 1024U;
}
