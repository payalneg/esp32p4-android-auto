/* V853 bench: NV12 -> XRGB -> CW portrait via DMA-BUF, RAM only. */
#define main tiny_main
#include "g2d-bench.c"
#undef main
static int open_g2d(const char *node){
 int fd=open(node,O_RDWR|O_NONBLOCK);
 if(fd<0)fail("open");
 struct v4l2_capability cap={0};
 xi(fd,VIDIOC_QUERYCAP,&cap,"QUERYCAP");
 if(strcmp((char*)cap.driver,"sun8i-v853-g2d"))exit(2);
 return fd;
}
static void finish(int fd,struct q *a,struct q *b){
 struct pollfd p={.fd=fd,.events=POLLIN};
 if(poll(&p,1,1500)<=0){fprintf(stderr,"timeout\n");exit(1);}
 deq(fd,b);deq(fd,a);
}
static void start(int fd,struct q *a,struct q *b){
 xi(fd,VIDIOC_STREAMON,&a->type,"output");
 xi(fd,VIDIOC_STREAMON,&b->type,"capture");
}
int main(int argc,char **argv){
 if(argc!=2)return 2;
 int f=open_g2d(argv[1]),r=open_g2d(argv[1]);
 struct q a={0},b={0},c={0},d={0};
 unsigned w=800,h=480;
 setup(f,&a,V4L2_BUF_TYPE_VIDEO_OUTPUT,w,h,V4L2_PIX_FMT_NV12);
 setup(f,&b,V4L2_BUF_TYPE_VIDEO_CAPTURE,w,h,V4L2_PIX_FMT_XBGR32);
 setup(r,&c,V4L2_BUF_TYPE_VIDEO_OUTPUT,w,h,V4L2_PIX_FMT_XBGR32);
 setup(r,&d,V4L2_BUF_TYPE_VIDEO_CAPTURE,h,w,V4L2_PIX_FMT_XBGR32);
 struct v4l2_control ctrl={.id=V4L2_CID_ROTATE,.value=90};
 xi(r,VIDIOC_S_CTRL,&ctrl,"rotate");
 allocq(f,&a);allocq(f,&b);allocq(r,&d);
 if(a.f.bytesperline!=w||b.f.bytesperline!=w*4||c.f.bytesperline!=w*4||
    d.f.bytesperline!=h*4||a.len<w*h*3/2||b.len<w*h*4||d.len<w*h*4||
    b.f.sizeimage!=c.f.sizeimage)return 2;
 struct v4l2_exportbuffer exp={.type=b.type,.flags=O_CLOEXEC|O_RDWR};
 xi(f,VIDIOC_EXPBUF,&exp,"export");
 struct v4l2_requestbuffers req={.type=c.type,.count=1,.memory=V4L2_MEMORY_DMABUF};
 xi(r,VIDIOC_REQBUFS,&req,"import");
 static const unsigned char colors[][4]={{16,128,128,0},{235,128,128,0},{81,90,240,0},{145,54,34,0},{41,240,110,0}};
 uint8_t *base=a.map;
 for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++){
  const unsigned char *p=colors[(x/16+2*(y/16))%5];
  base[y*w+x]=p[0];
  if(!((x|y)&1)){unsigned off=w*h+y/2*w+x;base[off]=p[1];base[off+1]=p[2];}
 }
 uint64_t conv=0,rot=0,max=0;
 for(unsigned i=0;i<32;i++){
  uint64_t t=us();
  enq(f,&b,0);enq(f,&a,a.f.sizeimage);if(!i)start(f,&a,&b);
  finish(f,&a,&b);
  uint64_t m=us();
  struct v4l2_buffer q={.type=c.type,.memory=V4L2_MEMORY_DMABUF,.m.fd=exp.fd,.bytesused=c.f.sizeimage,.length=c.f.sizeimage};
  enq(r,&d,0);xi(r,VIDIOC_QBUF,&q,"QBUF import");if(!i)start(r,&c,&d);
  finish(r,&c,&d);
  uint64_t e=us();
  if(i>=2){conv+=m-t;rot+=e-m;if(e-t>max)max=e-t;}
 }
 unsigned mismatch=0,bad=0;
 const uint32_t *mid=b.map,*dst=d.map;
 for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++){
  uint32_t v=dst[x*h+h-1-y];
  mismatch+=mid[y*w+x]!=v;
  if(x%16<2||x%16>13||y%16<2||y%16>13)continue;
  unsigned col=(x/16+2*(y/16))%5;
  for(unsigned k=0;k<3;k++)bad+=abs((int)((v>>(16-8*k))&255)-((col==1||col==k+2)?255:0))>12;
 }
 printf("30 frames: convert %llu us rotate %llu us max total %llu us mismatch %u channels_bad %u\n",(unsigned long long)(conv/30),(unsigned long long)(rot/30),(unsigned long long)max,mismatch,bad);
 xi(r,VIDIOC_STREAMOFF,&c.type,"stop");xi(r,VIDIOC_STREAMOFF,&d.type,"stop");
 xi(f,VIDIOC_STREAMOFF,&a.type,"stop");xi(f,VIDIOC_STREAMOFF,&b.type,"stop");
 close(r);close(exp.fd);close(f);
 return mismatch||bad;
}
