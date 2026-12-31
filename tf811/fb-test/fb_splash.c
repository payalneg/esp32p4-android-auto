#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#define SW 800u
#define SH 480u
static uint32_t pack(unsigned x, struct fb_bitfield f) {
    if (!f.length || f.length > 8 || f.offset + f.length > 32 || f.msb_right) return 0;
    return ((x*((1u<<f.length)-1u)+127u)/255u)<<f.offset;
}
int main(void) {
    uint32_t *img=malloc(SW*SH*4u); if(!img) return 1;
    if(fread(img,4,SW*SH,stdin)!=SW*SH) { fputs("TF811: splash input incomplete\n",stderr); return 2; }
    int fd=open("/dev/fb0",O_RDWR|O_CLOEXEC); if(fd<0) {perror("/dev/fb0"); return 3;}
    struct fb_var_screeninfo v; struct fb_fix_screeninfo f;
    if(ioctl(fd,FBIOGET_VSCREENINFO,&v)||ioctl(fd,FBIOGET_FSCREENINFO,&f)){perror("FBIOGET"); return 4;}
    fprintf(stderr,"TF811: framebuffer %ux%u bpp=%u stride=%u mem=%u offs=%u,%u RGB=%u/%u/%u\n",v.xres,v.yres,v.bits_per_pixel,f.line_length,f.smem_len,v.xoffset,v.yoffset,v.red.offset,v.green.offset,v.blue.offset);
    unsigned n=v.bits_per_pixel/8;
    if((n!=2&&n!=3&&n!=4)||!v.xres||!v.yres||!f.smem_len||(uint64_t)(v.xoffset+v.xres)*n>f.line_length||(uint64_t)(v.yoffset+v.yres-1)*f.line_length+(uint64_t)(v.xoffset+v.xres)*n>f.smem_len){fputs("TF811: unsupported framebuffer geometry\n",stderr);return 5;}
    uint8_t *m=mmap(NULL,f.smem_len,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0); if(m==MAP_FAILED){perror("mmap");return 6;}
    int portrait=v.yres>v.xres;
    for(unsigned y=0;y<v.yres;y++)for(unsigned x=0;x<v.xres;x++){
        unsigned sx=portrait ? (unsigned)((uint64_t)y*SW/v.yres) : (unsigned)((uint64_t)x*SW/v.xres);
        unsigned sy=portrait ? SH-1-(unsigned)((uint64_t)x*SH/v.xres) : (unsigned)((uint64_t)y*SH/v.yres);
        uint32_t c=img[sy*SW+sx]; uint32_t p=pack((c>>16)&255,v.red)|pack((c>>8)&255,v.green)|pack(c&255,v.blue)|pack(255,v.transp);
        uint8_t *dst=m+(size_t)(y+v.yoffset)*f.line_length+(size_t)(x+v.xoffset)*n;
        for(unsigned j=0;j<n;j++)dst[j]=(uint8_t)(p>>(j*8));
    }
    ioctl(fd,FBIOBLANK,FB_BLANK_UNBLANK); ioctl(fd,FBIOPAN_DISPLAY,&v);
    fprintf(stderr,"TF811: SUPER VESC splash drawn, rotation=%s\n",portrait?"90 degrees":"landscape");
    munmap(m,f.smem_len); close(fd); free(img); return 0;
}
