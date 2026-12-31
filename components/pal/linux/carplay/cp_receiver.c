/* Portable receiver for locally running, authorized CarPlay SDK sidecars. */
#define _POSIX_C_SOURCE 200809L
#include "cp_wire.h"
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <string.h>
#include "cp_receiver.h"
static int read_exact(int fd,void *buf,size_t n){uint8_t *p=buf;size_t total=n;while(n){ssize_t a=read(fd,p,n);if(a==0){if(n==total)return 0;errno=EPROTO;return -1;}if(a<0){if(errno==EINTR)continue;return -1;}p+=a;n-=(size_t)a;}return 1;}
int cp_receive_fd(int fd,cp_receive_cb cb,void *ctx){
  uint8_t h[12]; for(;;){int r=read_exact(fd,h,sizeof(h));if(r!=1)return r;
    uint32_t type=cp_get_u32(h+4),n=cp_get_u32(h+8);
    if(cp_get_u32(h)!=CP_WIRE_MAGIC || n>CP_WIRE_MAX || (type!=CP_WIRE_SESSION && type!=CP_WIRE_VIDEO && type!=CP_WIRE_STATUS && type!=CP_WIRE_READY) || (type==CP_WIRE_SESSION && n!=8) || (type==CP_WIRE_READY && n!=1)){errno=EPROTO;return -1;}
    uint8_t *p=n?malloc(n):NULL;if(n&&!p)return -1;
    if(n&&read_exact(fd,p,n)!=1){free(p);errno=EPROTO;return -1;}
    if(type==CP_WIRE_READY && p[0]>1){free(p);errno=EPROTO;return -1;}
    if(cb)cb(type,p,n,ctx);
    free(p);
  }
}
int cp_connect_local(const char *path){struct sockaddr_un a;memset(&a,0,sizeof(a));a.sun_family=AF_UNIX;if(!path||strlen(path)>=sizeof(a.sun_path)){errno=EINVAL;return -1;}strcpy(a.sun_path,path);int fd=socket(AF_UNIX,SOCK_STREAM,0);if(fd<0)return -1;if(connect(fd,(struct sockaddr*)&a,sizeof(a))<0){int e=errno;close(fd);errno=e;return -1;}return fd;}
