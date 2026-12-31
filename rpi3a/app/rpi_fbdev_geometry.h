#ifndef RPI_FBDEV_GEOMETRY_H
#define RPI_FBDEV_GEOMETRY_H
#include <stdbool.h>
#include <stdint.h>
/* Logical frame is already flipped by the renderer when requested. */
static inline void rpi_fbdev_map_pixel(uint32_t x, uint32_t y,
        uint32_t w, uint32_t h, uint32_t phys_w, uint32_t phys_h,
        bool portrait, uint32_t *px, uint32_t *py)
{
    const uint32_t ox=(phys_w-(portrait?h:w))/2;
    const uint32_t oy=(phys_h-(portrait?w:h))/2;
    *px=ox+(portrait?h-1-y:x);
    *py=oy+(portrait?x:y);
}
/* Inverse mapping in the centered physical rectangle, with no offsets. */
static inline uint32_t rpi_fbdev_source_index(uint32_t px, uint32_t py,
        uint32_t w, uint32_t h, bool portrait)
{
    return portrait ? (h-1-px)*w+py : py*w+px;
}
#endif
