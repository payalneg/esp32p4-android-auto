/* Optional 32-bit sidecar. OEM library must be separately provided/licensed for this device. */
#define _GNU_SOURCE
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
/* TF811 OEM client only. No session creation, activation or credential
 * handling here. Require OEM session + CarPlay mode + actual Annex B stream.
 * State/device values verified for the TF811 OEM libzlink pair:
 * session_state_send -> north_control_state_send -> session_state_cb.
 * The wire callback phone argument is the logged current_device.
 * Wired CP=1, wireless CP=5, wired AA=3, wireless AA=7.
 * Only wireless CP has been exercised in the stock UI on this board. */
enum { ZLINK_STARTING=3, ZLINK_STREAMING=4,
       ZLINK_CP_WIRED=1, ZLINK_CP_WIRELESS=5 };
static pthread_mutex_t state_lock=PTHREAD_MUTEX_INITIALIZER;
static int session_state,streaming,cp_mode,ready,phone_type;
static void (*touch)(int,int,int);
static int is_carplay(int phone) {
    return phone==ZLINK_CP_WIRED || phone==ZLINK_CP_WIRELESS;
}
static void on_state(int state,int phone,void *user) {
    (void)user;
    pthread_mutex_lock(&state_lock);
    /* A fresh STARTING is a new session even for the same phone type.
     * Retain a mode notification only on 3 -> 4 or duplicate 4
     * within the same CP session. Anything else invalidates readiness. */
    int same_session=is_carplay(phone) && phone==phone_type &&
        state==ZLINK_STREAMING &&
        (session_state==ZLINK_STARTING || session_state==ZLINK_STREAMING);
    if(!same_session) {
        cp_mode=0;
        if(ready){uint8_t zero=0;send_frame(CP_WIRE_READY,&zero,1);ready=0;}
    }
    session_state=state;
    streaming=(state==ZLINK_STREAMING && is_carplay(phone));
    phone_type=phone;
    uint8_t p[8];cp_put_u32(p,state);cp_put_u32(p+4,phone);
    send_frame(CP_WIRE_SESSION,p,8);
    fprintf(stderr,"OEM state=%d phone=%d\n",state,phone);
    pthread_mutex_unlock(&state_lock);
}
static void on_cp(int a,int b,int c,int d,int e,int f,void *ctx) {
    (void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)ctx;
    pthread_mutex_lock(&state_lock);
    /* Some SDK sessions send the mode callback before state=4.
     * Latch only after the CP STARTING/STREAMING event: never across
     * idle, an AA/unknown session, or a reconnect boundary. */
    if(is_carplay(phone_type) &&
       (session_state==ZLINK_STARTING || session_state==ZLINK_STREAMING))cp_mode=1;
    pthread_mutex_unlock(&state_lock);
}
static void on_video(char *data,int n,void *info,void *user) {
    (void)info;(void)user;
    if(!data||n<5||n>(int)CP_WIRE_MAX||data[0]||data[1]||
       !(data[2]==1||(!data[2]&&data[3]==1)))return;
    pthread_mutex_lock(&state_lock);
    if(cp_mode&&streaming) {
        if(!ready){uint8_t one=1;send_frame(CP_WIRE_READY,&one,1);ready=1;}
        send_frame(CP_WIRE_VIDEO,data,n);
    }
    pthread_mutex_unlock(&state_lock);
}
static int input_loop(void) {
    uint8_t p[24];size_t used=0;
    while(running) {
        struct pollfd f={conn,POLLIN,0};
        int r=poll(&f,1,250);
        if(r<0 && errno==EINTR)continue;
        if(r<0)return 1;
        if(!r)continue;
        ssize_t n=recv(conn,p+used,sizeof p-used,0);
        if(n==0)return 0;
        if(n<0){if(errno==EINTR)continue;return 1;}
        used+=n;if(used<sizeof p)continue;used=0;
        unsigned x=cp_get_u32(p+12),y=cp_get_u32(p+16),down=cp_get_u32(p+20);
        if(cp_get_u32(p)!=CP_WIRE_MAGIC||cp_get_u32(p+4)!=CP_WIRE_TOUCH||
           cp_get_u32(p+8)!=12||x>=800||y>=480||down>1)return 2;
        pthread_mutex_lock(&state_lock);int allow=ready;pthread_mutex_unlock(&state_lock);
        if(allow && touch)touch(x,y,down);
    }
    return 0;
}
static int bind_local(const char *path){struct sockaddr_un a;memset(&a,0,sizeof a);a.sun_family=AF_UNIX;if(strlen(path)>=sizeof a.sun_path){errno=EINVAL;return -1;}strcpy(a.sun_path,path);int fd=socket(AF_UNIX,SOCK_STREAM,0);if(fd<0)return -1;umask(0077);if(bind(fd,(struct sockaddr*)&a,sizeof a)<0){close(fd);return -1;}if(listen(fd,1)<0){close(fd);unlink(path);return -1;}return fd;}
#ifdef TF811_ISOLATED_BENCH
#include "session_bench.h"
#endif
int main(int argc,char **argv){if(argc<3 || (strcmp(argv[1],"--sdk") && strcmp(argv[1],"--mock"))){fprintf(stderr,"usage: %s --sdk|--mock socket-path\n",argv[0]);return 2;}signal(SIGPIPE,SIG_IGN);signal(SIGINT,stop);signal(SIGTERM,stop);int listener=bind_local(argv[2]);if(listener<0){perror("bind");return 2;}fprintf(stderr,"CP bridge awaiting app: %s\n",argv[2]);conn=accept(listener,NULL,NULL);if(conn<0){perror("accept");close(listener);unlink(argv[2]);return 2;}struct ucred cred; socklen_t len=sizeof cred;
 if(getsockopt(conn,SOL_SOCKET,SO_PEERCRED,&cred,&len)||cred.uid!=geteuid()){close(conn);close(listener);unlink(argv[2]);return 2;}
 int rc=0;
 if(!strcmp(argv[1],"--mock")){uint8_t video[]={0,0,0,1,0x65,0x88};on_state(0,0,NULL);on_video((char*)video,sizeof video,NULL,NULL);}
 else {void *lib=dlopen("libzlink.so",RTLD_NOW|RTLD_LOCAL); if(!lib){fprintf(stderr,"CarPlay SDK unavailable: %s\n",dlerror());rc=3;goto finish;}
 void*(*init)(void*)=(void*)cp_dlsym(lib,"libzlink_init");void(*deinit)(void*)=(void*)cp_dlsym(lib,"libzlink_deinit");
 void(*reg_state)(void(*)(int,int,void*))=(void*)cp_dlsym(lib,"libzlink_session_state_cb_init");void(*reg_video)(void(*)(char*,int,void*,void*))=(void*)cp_dlsym(lib,"libzlink_video_data_cb_init");
 void(*reg_cp)(void(*)(int,int,int,int,int,int,void*))=(void*)cp_dlsym(lib,"libzlink_cp_mode_change_cb_init");
 touch=(void*)cp_dlsym(lib,"libzlink_touch_event");
 if(!init||!deinit||!reg_state||!reg_video||!reg_cp||!touch){fprintf(stderr,"CarPlay SDK ABI mismatch\n");rc=4;dlclose(lib);goto finish;}
 uint32_t user[2]={0};reg_cp(on_cp);reg_state(on_state);reg_video(on_video);void *handle=init(user);if(!handle){fprintf(stderr,"CarPlay SDK client initialization failed\n");rc=5;dlclose(lib);goto finish;}
 const char *status="SDK client initialized; phone session not configured";send_frame(CP_WIRE_STATUS,status,strlen(status));
 /* Normal provider attaches only. Session initialization is restricted to the isolated test. */
#ifdef TF811_ISOLATED_BENCH
 usleep(350000);
 fprintf(stderr,"session init send rc=%d\n",begin_bench_session(lib));
#endif
 rc=input_loop();shutdown(conn,SHUT_RDWR);deinit(handle);dlclose(lib);}
 finish:close(conn);close(listener);unlink(argv[2]);return rc;}

