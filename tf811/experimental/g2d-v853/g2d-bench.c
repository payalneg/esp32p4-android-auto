/* Standalone bench validation of V4L2 G2D with tiny buffers only. No display or VESC access. */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
static void fail(const char *s){perror(s);exit(1);}
static void xi(int fd,unsigned long req,void *arg,const char *s){int rc;do rc=ioctl(fd,req,arg);while(rc<0&&errno==EINTR);if(rc<0)fail(s);}
static uint64_t us(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000000+t.tv_nsec/1000;}
struct q { enum v4l2_buf_type type; struct v4l2_pix_format f; void *map; size_t len; };
static void setup(int fd,struct q *q,enum v4l2_buf_type t,unsigned w,unsigned h,unsigned fmt){
 q->type=t; struct v4l2_format f={.type=t};f.fmt.pix.width=w;f.fmt.pix.height=h;f.fmt.pix.pixelformat=fmt;f.fmt.pix.field=V4L2_FIELD_NONE;
 if(fmt==V4L2_PIX_FMT_NV12){f.fmt.pix.colorspace=V4L2_COLORSPACE_SMPTE170M;f.fmt.pix.ycbcr_enc=V4L2_YCBCR_ENC_601;f.fmt.pix.quantization=V4L2_QUANTIZATION_LIM_RANGE;}
 xi(fd,VIDIOC_S_FMT,&f,"S_FMT");q->f=f.fmt.pix;if(q->f.width!=w||q->f.height!=h||q->f.pixelformat!=fmt){fprintf(stderr,"unexpected format\n");exit(1);} }
static void allocq(int fd,struct q *q){struct v4l2_requestbuffers r={.count=1,.type=q->type,.memory=V4L2_MEMORY_MMAP};xi(fd,VIDIOC_REQBUFS,&r,"REQBUFS");if(r.count<1)exit(1);struct v4l2_buffer b={.type=q->type,.memory=V4L2_MEMORY_MMAP};xi(fd,VIDIOC_QUERYBUF,&b,"QUERYBUF");q->len=b.length;q->map=mmap(NULL,b.length,PROT_READ|PROT_WRITE,MAP_SHARED,fd,b.m.offset);if(q->map==MAP_FAILED)fail("mmap");}
static void enq(int fd,struct q *q,unsigned n){struct v4l2_buffer b={.type=q->type,.memory=V4L2_MEMORY_MMAP,.bytesused=n};xi(fd,VIDIOC_QBUF,&b,"QBUF");}
static void deq(int fd,struct q *q){struct v4l2_buffer b={.type=q->type,.memory=V4L2_MEMORY_MMAP};xi(fd,VIDIOC_DQBUF,&b,"DQBUF");if(b.flags&V4L2_BUF_FLAG_ERROR){fprintf(stderr,"hardware error\n");exit(1);}}
static uint16_t pattern(unsigned x,unsigned y){return (uint16_t)(((x&31)<<11)|((y&63)<<5)|((x^y)&31));}
int main(int argc,char **argv){
 if(argc!=3){fprintf(stderr,"usage: %s /dev/videoN rotate|convert\n",argv[0]);return 2;}int rotate=!strcmp(argv[2],"rotate");if(!rotate&&strcmp(argv[2],"convert"))return 2;
 int fd=open(argv[1],O_RDWR|O_NONBLOCK);if(fd<0)fail("open");struct v4l2_capability cap={0};xi(fd,VIDIOC_QUERYCAP,&cap,"QUERYCAP");printf("driver %s card %s\n",cap.driver,cap.card);if(strcmp((char*)cap.driver,"sun8i-v853-g2d")){fprintf(stderr,"wrong device\n");return 2;}
 struct q a={0},b={0};unsigned w=64,h=48;setup(fd,&a,V4L2_BUF_TYPE_VIDEO_OUTPUT,w,h,rotate?V4L2_PIX_FMT_RGB565:V4L2_PIX_FMT_NV12);setup(fd,&b,V4L2_BUF_TYPE_VIDEO_CAPTURE,rotate?h:w,rotate?w:h,rotate?V4L2_PIX_FMT_RGB565:V4L2_PIX_FMT_XBGR32);
 struct v4l2_control ctrl={.id=V4L2_CID_ROTATE,.value=rotate?90:0};xi(fd,VIDIOC_S_CTRL,&ctrl,"rotate control");allocq(fd,&a);allocq(fd,&b);memset(a.map,0,a.len);memset(b.map,0x55,b.len);
 /* Exercise pitch and both chroma channels with 16x16 color blocks.
  * BT.601 studio-range black, white, red, green, blue. */
 static const uint8_t colors[][6]={
     {16,128,128,0,0,0}, {235,128,128,255,255,255},
     {81,90,240,255,0,0}, {145,54,34,0,255,0}, {41,240,110,0,0,255}
 };
 unsigned ap=a.f.bytesperline,bp=b.f.bytesperline;
 if(ap<w*(rotate?2:1)||bp<b.f.width*(rotate?2:4)||
    (uint64_t)ap*h*(rotate?2:3)/2>a.len||(uint64_t)bp*b.f.height>b.len||
    a.f.sizeimage>a.len||b.f.sizeimage>b.len)return 2;
 for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++){
     uint8_t *line=(uint8_t*)a.map+y*ap;
     if(rotate)((uint16_t*)line)[x]=pattern(x,y);
     else {
         const uint8_t *c=colors[(x/16+2*(y/16))%5];
         line[x]=c[0];
         if(!((x|y)&1)){
             uint8_t *uv=(uint8_t*)a.map+ap*(h+y/2)+x;
             uv[0]=c[1];uv[1]=c[2];
         }
     }
 }
 enq(fd,&b,0);enq(fd,&a,a.f.sizeimage);xi(fd,VIDIOC_STREAMON,&a.type,"STREAMON output");uint64_t t=us();xi(fd,VIDIOC_STREAMON,&b.type,"STREAMON capture");struct pollfd pf={.fd=fd,.events=POLLIN};if(poll(&pf,1,1000)<=0){fprintf(stderr,"G2D timeout\n");return 1;}deq(fd,&b);deq(fd,&a);printf("job %llu us, output %ux%u stride %u\n",(unsigned long long)(us()-t),b.f.width,b.f.height,b.f.bytesperline);
 unsigned bad=0,bad2=0;if(rotate){for(unsigned y=0;y<w;y++)for(unsigned x=0;x<h;x++){uint16_t got=((uint16_t*)((uint8_t*)b.map+y*b.f.bytesperline))[x];bad+=got!=pattern(y,h-1-x);bad2+=got!=pattern(w-1-y,x);}printf("CW mismatches=%u, CCW mismatches=%u\n",bad,bad2);
 /* Android Auto requires clockwise rotation, not just either transpose. */
 }else{
    unsigned tested=0;
    for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++){
        /* Exclude color boundaries where chroma interpolation is valid. */
        if(x%16<2||x%16>13||y%16<2||y%16>13)continue;
        const uint8_t *c=colors[(x/16+2*(y/16))%5];
        uint32_t val=((uint32_t*)((uint8_t*)b.map+y*bp))[x];
        tested++;
        if(abs((int)((val>>16)&255)-c[3])>12 ||
           abs((int)((val>>8)&255)-c[4])>12 ||
           abs((int)(val&255)-c[5])>12){
            if(!bad)printf("first mismatch %u,%u got %06x expected %02x%02x%02x\n",
                          x,y,val&0xffffff,c[3],c[4],c[5]);
            bad++;
        }
    }
    printf("color mismatches=%u/%u\n",bad,tested);
 }
 xi(fd,VIDIOC_STREAMOFF,&a.type,"STREAMOFF output");xi(fd,VIDIOC_STREAMOFF,&b.type,"STREAMOFF capture");munmap(a.map,a.len);munmap(b.map,b.len);close(fd);printf("%s\n",bad?"FAIL":"PASS");return bad?1:0;
}