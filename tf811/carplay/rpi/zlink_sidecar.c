/* Optional 32-bit sidecar. OEM library must be separately provided/licensed for this device. */
#define _POSIX_C_SOURCE 200809L
#include "cp_wire.h"
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <poll.h>
#include <sys/un.h>
#include <unistd.h>
#ifdef __arm__
extern void *cp_dlsym(void*,const char*) __asm__("dlsym");
#else
#define cp_dlsym dlsym
#endif
static int conn=-1;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t running=1;
static void stop(int s){(void)s;running=0;}
static int send_all(const void *buf,size_t sz){const uint8_t*p=buf;while(sz){struct pollfd f={conn,POLLOUT,0};int ready=poll(&f,1,1000);if(ready<0&&errno==EINTR)continue;if(ready<=0||!(f.revents&POLLOUT))return -1;ssize_t n=send(conn,p,sz,MSG_NOSIGNAL|MSG_DONTWAIT);if(n<0&&(errno==EINTR||errno==EAGAIN))continue;if(n<=0)return -1;sz-=(size_t)n;p+=n;}return 0;}
static void send_frame(uint32_t type,const void *buf,size_t n){if(n>CP_WIRE_MAX)return;uint8_t h[12];cp_put_u32(h,CP_WIRE_MAGIC);cp_put_u32(h+4,type);cp_put_u32(h+8,(uint32_t)n);pthread_mutex_lock(&lock);if(conn>=0&&(send_all(h,sizeof h)<0||(n&&send_all(buf,n)<0))){shutdown(conn,SHUT_RDWR);running=0;}pthread_mutex_unlock(&lock);}
static void on_state(int state,int phone,void *user){(void)user;uint8_t p[8];cp_put_u32(p,(uint32_t)state);cp_put_u32(p+4,(uint32_t)phone);send_frame(CP_WIRE_SESSION,p,sizeof p);}
static void on_video(char *data,int n,void *info,void *user){(void)info;(void)user;if(data&&n>0)send_frame(CP_WIRE_VIDEO,data,(size_t)n);}
static int bind_local(const char *path){struct sockaddr_un a;memset(&a,0,sizeof a);a.sun_family=AF_UNIX;if(strlen(path)>=sizeof a.sun_path){errno=EINVAL;return -1;}strcpy(a.sun_path,path);int fd=socket(AF_UNIX,SOCK_STREAM,0);if(fd<0)return -1;umask(0077);if(bind(fd,(struct sockaddr*)&a,sizeof a)<0){close(fd);return -1;}if(listen(fd,1)<0){close(fd);unlink(path);return -1;}return fd;}
int main(int argc,char **argv){if(argc<3 || (strcmp(argv[1],"--sdk") && strcmp(argv[1],"--mock"))){fprintf(stderr,"usage: %s --sdk|--mock socket-path\n",argv[0]);return 2;}signal(SIGPIPE,SIG_IGN);signal(SIGINT,stop);signal(SIGTERM,stop);int listener=bind_local(argv[2]);if(listener<0){perror("bind");return 2;}fprintf(stderr,"CP bridge awaiting app: %s\n",argv[2]);conn=accept(listener,NULL,NULL);if(conn<0){perror("accept");close(listener);unlink(argv[2]);return 2;}int rc=0;
 if(!strcmp(argv[1],"--mock")){uint8_t video[]={0,0,0,1,0x65,0x88};on_state(0,0,NULL);on_video((char*)video,sizeof video,NULL,NULL);}
 else {void *lib=dlopen("libzlink.so",RTLD_NOW|RTLD_LOCAL); if(!lib){fprintf(stderr,"CarPlay SDK unavailable: %s\n",dlerror());rc=3;goto finish;}
 void*(*init)(void*)=(void*)cp_dlsym(lib,"libzlink_init");void(*deinit)(void*)=(void*)cp_dlsym(lib,"libzlink_deinit");
 void(*reg_state)(void(*)(int,int,void*))=(void*)cp_dlsym(lib,"libzlink_session_state_cb_init");void(*reg_video)(void(*)(char*,int,void*,void*))=(void*)cp_dlsym(lib,"libzlink_video_data_cb_init");
 if(!init||!deinit||!reg_state||!reg_video){fprintf(stderr,"CarPlay SDK ABI mismatch\n");rc=4;dlclose(lib);goto finish;}
 uint32_t user[2]={0};reg_state(on_state);reg_video(on_video);void *handle=init(user);if(!handle){fprintf(stderr,"CarPlay SDK client initialization failed\n");rc=5;dlclose(lib);goto finish;}
 const char *status="SDK client initialized; phone session not configured";send_frame(CP_WIRE_STATUS,status,strlen(status));
 /* Session configuration and touch calls intentionally wait for compatible official headers. */
 while(running){sleep(1);} deinit(handle);dlclose(lib);}
 finish:close(conn);close(listener);unlink(argv[2]);return rc;}

