/* TF811 PAL. Optional V853 mem2mem path. All calls under video mutex.
 * Pass 1: linear NV12 to XBGR32. Pass 2: DMA-BUF to CW portrait.
 * Only private mappings; never give the accelerator a scanout address. */
#include <linux/videodev2.h>
#include <poll.h>
#include <errno.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <stdlib.h>

enum { GW=800, GH=480 };
struct gq { enum v4l2_buf_type type; unsigned size; void *mem; size_t len; };
static struct {
    int f,r,shared;
    struct gq a,b,c,d;
    unsigned rows;
    bool started,failed;
} g={.f=-1,.r=-1,.shared=-1};

static int ctl(int fd,unsigned long op,void *arg){
    int rc;
    do rc=ioctl(fd,op,arg);while(rc<0 && errno==EINTR);
    return rc;
}
static void release_g2d(void){
    if(g.r>=0)close(g.r);
    if(g.shared>=0)close(g.shared);
    if(g.f>=0)close(g.f);
    if(g.a.mem && g.a.mem!=MAP_FAILED)munmap(g.a.mem,g.a.len);
    if(g.d.mem && g.d.mem!=MAP_FAILED)munmap(g.d.mem,g.d.len);
    g.a.mem=g.d.mem=NULL;
    g.r=g.f=g.shared=-1;
    g.started=false;
}
static int open_node(void){
    for(int i=0;i<8;i++){
        char name[32];snprintf(name,sizeof name,"/dev/video%d",i);
        int fd=open(name,O_RDWR|O_NONBLOCK|O_CLOEXEC);
        if(fd<0)continue;
        struct v4l2_capability cap={0};
        if(!ctl(fd,VIDIOC_QUERYCAP,&cap) && !strcmp((char*)cap.driver,"sun8i-v853-g2d"))return fd;
        close(fd);
    }
    return -1;
}
static bool fmtq(int fd,struct gq *q,bool cap,unsigned w,unsigned h,bool nv){
    q->type=cap?V4L2_BUF_TYPE_VIDEO_CAPTURE:V4L2_BUF_TYPE_VIDEO_OUTPUT;
    struct v4l2_format f={.type=q->type};
    struct v4l2_pix_format *p=&f.fmt.pix;
    unsigned fmt=nv?V4L2_PIX_FMT_NV12:V4L2_PIX_FMT_XBGR32;
    p->width=w;p->height=h;p->pixelformat=fmt;p->field=V4L2_FIELD_NONE;
    if(nv){
        p->colorspace=V4L2_COLORSPACE_SMPTE170M;
        p->ycbcr_enc=V4L2_YCBCR_ENC_601;
        p->quantization=V4L2_QUANTIZATION_LIM_RANGE;
    }
    q->size=nv?w*h*3/2:w*h*4;
    return !ctl(fd,VIDIOC_S_FMT,&f) && p->width==w && p->height==h &&
        p->bytesperline==w*(nv?1:4) && p->pixelformat==fmt && p->sizeimage==q->size;
}
static bool buffers(int fd,struct gq *q,bool map,bool shared){
    struct v4l2_requestbuffers req={.type=q->type,.count=1,
        .memory=shared?V4L2_MEMORY_DMABUF:V4L2_MEMORY_MMAP};
    if(ctl(fd,VIDIOC_REQBUFS,&req)||!req.count)return false;
    if(!map)return true;
    struct v4l2_buffer b={.type=q->type,.memory=V4L2_MEMORY_MMAP};
    if(ctl(fd,VIDIOC_QUERYBUF,&b)||b.length<q->size)return false;
    q->len=b.length;
    q->mem=mmap(NULL,b.length,PROT_READ|PROT_WRITE,MAP_SHARED,fd,b.m.offset);
    return q->mem!=MAP_FAILED;
}
static bool setup_g2d(unsigned rows){
    g.rows=rows;
    g.f=open_node();if(g.f<0)return false;
    g.r=open_node();if(g.r<0)return false;
    struct v4l2_control rot={.id=V4L2_CID_ROTATE,.value=90};
    struct v4l2_exportbuffer exp={.type=V4L2_BUF_TYPE_VIDEO_CAPTURE,.flags=O_CLOEXEC|O_RDWR};
    if(!fmtq(g.f,&g.a,false,GW,rows,true)||!fmtq(g.f,&g.b,true,GW,rows,false)||
       !fmtq(g.r,&g.c,false,GW,rows,false)||!fmtq(g.r,&g.d,true,rows,GW,false)||
       ctl(g.r,VIDIOC_S_CTRL,&rot)||!buffers(g.f,&g.a,true,false)||
       !buffers(g.f,&g.b,false,false)||!buffers(g.r,&g.d,true,false)||
       ctl(g.f,VIDIOC_EXPBUF,&exp))return false;
    g.shared=exp.fd;
    return buffers(g.r,&g.c,false,true);
}
static bool run_pass(int fd,struct gq *a,struct gq *b,int input){
    struct v4l2_buffer out={.type=b->type,.memory=V4L2_MEMORY_MMAP};
    struct v4l2_buffer in={.type=a->type,.bytesused=a->size,.memory=V4L2_MEMORY_MMAP};
    if(input>=0){in.memory=V4L2_MEMORY_DMABUF;in.m.fd=input;in.length=a->size;}
    if(ctl(fd,VIDIOC_QBUF,&out)||ctl(fd,VIDIOC_QBUF,&in))return false;
    if(!g.started && (ctl(fd,VIDIOC_STREAMON,&a->type)||ctl(fd,VIDIOC_STREAMON,&b->type)))return false;
    struct pollfd p={.fd=fd,.events=POLLIN};
    int pr;
    do pr=poll(&p,1,1200); while(pr<0 && errno==EINTR);
    if(pr<=0 || !(p.revents&POLLIN))return false;
    return !ctl(fd,VIDIOC_DQBUF,&out)&&!ctl(fd,VIDIOC_DQBUF,&in)&&
           !((in.flags|out.flags)&V4L2_BUF_FLAG_ERROR);
}
static bool g2d_frame(uint32_t *dst,const uint8_t *y,const uint8_t *uv,unsigned sy,unsigned suv){
    if(g.failed||sy<GW||suv<GW)return false;
    if(g.f<0){
        const char *opt=getenv("VESC_G2D");
        if(!opt||strcmp(opt,"1"))return false;
        if(!setup_g2d(GH)){
            release_g2d();
            if(!setup_g2d(96))goto failed;
        }
        fprintf(stderr,"pal_g2d: NV12 -> XRGB -> CW rows=%u strides=%u/%u\n",g.rows,sy,suv);
    }
    for(unsigned i=0;i<GH;i+=g.rows){
        uint8_t *a=g.a.mem;
        if(sy==GW)memcpy(a,y+i*sy,GW*g.rows);
        else for(unsigned j=0;j<g.rows;j++)memcpy(a+j*GW,y+(i+j)*sy,GW);
        a+=GW*g.rows;
        if(suv==GW)memcpy(a,uv+(i/2)*suv,GW*g.rows/2);
        else for(unsigned j=0;j<g.rows/2;j++)memcpy(a+j*GW,uv+(i/2+j)*suv,GW);
        if(!run_pass(g.f,&g.a,&g.b,-1)||!run_pass(g.r,&g.c,&g.d,g.shared))goto failed;
        g.started=true;
        if(g.rows==GH)memcpy(dst,g.d.mem,GW*GH*4);
        else for(unsigned j=0;j<GW;j++)
            memcpy(dst+j*GH+(GH-i-g.rows),(uint32_t*)g.d.mem+j*g.rows,g.rows*4);
    }
    return true;
failed:
    fprintf(stderr,"pal_g2d: fallback NEON2 errno=%d\n",errno);
    release_g2d();g.failed=true;return false;
}
