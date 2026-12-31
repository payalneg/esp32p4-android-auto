#include "rpi_fbdev_geometry.h"
#include <assert.h>
#include <stdio.h>
static void check(uint32_t pw, uint32_t ph, bool portrait) {
  const uint32_t w=800,h=480;
  uint32_t ox=(pw-(portrait?h:w))/2,oy=(ph-(portrait?w:h))/2;
  for(uint32_t y=0;y<h;y++) for(uint32_t x=0;x<w;x++) {
    uint32_t px,py;
    rpi_fbdev_map_pixel(x,y,w,h,pw,ph,portrait,&px,&py);
    assert(px<pw && py<ph && px>=ox && py>=oy);
    assert(rpi_fbdev_source_index(px-ox,py-oy,w,h,portrait)==y*w+x);
  }
}
int main(void) {
  check(480,854,true); check(854,480,false); check(800,480,false);
  uint32_t x,y; rpi_fbdev_map_pixel(0,0,800,480,480,854,true,&x,&y); assert(x==479 && y==27);
  rpi_fbdev_map_pixel(799,479,800,480,480,854,true,&x,&y); assert(x==0 && y==826);
  puts("framebuffer rotation and inverse mapping PASS"); return 0;
}
