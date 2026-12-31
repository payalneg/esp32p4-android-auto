#define _GNU_SOURCE
#include "rpi_carplay.h"
#include "projection_owner.h"
#include "cp_receiver.h"
#include "cp_wire.h"
#include "rpi_fbdev.h"
#include "h264_pipe.h"
#include "touch_input.h"
#include "rpi_h264_session.h"
#include <stdatomic.h>
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/types.h>

static atomic_bool running=false, connected=false;
static pthread_t worker;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int live_fd=-1;
static bool started=false;
static char path[108];
static bool provider_ready=false, owns_projection=false;
static bool down;
static int last_x,last_y;
void rpi_carplay_touch(int x,int y,bool pressed) {
    pthread_mutex_lock(&lock);
    if(live_fd>=0 && atomic_load(&connected)) {
        if(!pressed){x=last_x;y=last_y;}
        if(x>=0 && x<800 && y>=0 && y<480 &&
           (pressed!=down || (pressed && (last_x!=x || last_y!=y)))) {
            uint8_t frame[24];
            cp_put_u32(frame,CP_WIRE_MAGIC); cp_put_u32(frame+4,CP_WIRE_TOUCH);
            cp_put_u32(frame+8,12); cp_put_u32(frame+12,x);
            cp_put_u32(frame+16,y); cp_put_u32(frame+20,pressed);
            /* Never wait for the SDK in the LVGL thread. A short write
             * invalidates framing; close instead of risking a stuck press. */
            if(send(live_fd,frame,sizeof frame,MSG_NOSIGNAL|MSG_DONTWAIT)!=sizeof frame)
                shutdown(live_fd,SHUT_RDWR);
            else {down=pressed;last_x=x;last_y=y;}
        }
    }
    pthread_mutex_unlock(&lock);
}

static bool annexb(const uint8_t *p,size_t n) {
    return n>=4 && p[0]==0 && p[1]==0 &&
           (p[2]==1 || (p[2]==0 && p[3]==1));
}
static void release_projection(void) {
    if(!owns_projection)return;
    pthread_mutex_lock(&lock);
    atomic_store(&connected,false); down=false;
    pthread_mutex_unlock(&lock);
    rpi_fbdev_set_video_active(false);
    rpi_h264_reset_session();
    touch_input_set_mode(TOUCH_MODE_LVGL);
    projection_release(PROJECTION_CARPLAY);
    owns_projection=false;
}
static void handle_frame(uint32_t type,const uint8_t *data,size_t size,void *ctx) {
    (void)ctx;
    if(type==CP_WIRE_READY && size==1) {
        provider_ready=(data[0]==1);
        if(!provider_ready)release_projection();
        return;
    }
    if(type==CP_WIRE_SESSION && size==8) {
        fprintf(stderr,"CarPlay provider session event=%u type=%u\n",
                cp_get_u32(data),cp_get_u32(data+4));
        return;
    }
    if(type!=CP_WIRE_VIDEO || !provider_ready || !annexb(data,size))return;
    if(!owns_projection) {
        if(!projection_try_acquire(PROJECTION_CARPLAY))return;
        if(h264_pipe_init()!=ESP_OK) {
            projection_release(PROJECTION_CARPLAY);
            return;
        }
        owns_projection=true;
        /* evdev intercepts CarPlay touches before LVGL or AA. */
        touch_input_set_mode(TOUCH_MODE_LVGL);
        rpi_fbdev_set_video_active(true);
        atomic_store(&connected,true);
    }
    if(atomic_load(&running))h264_pipe_push(data,size,NULL,NULL);
}
static void *receive_worker(void *arg) {
    (void)arg;
    while(atomic_load(&running)) {
        int fd=cp_connect_local(path);
        if(fd<0) {usleep(250000);continue;}
        /* Provider must be local and run as same uid as this application. */
        struct ucred cred={0}; socklen_t len=sizeof cred;
        if(getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&cred,&len)!=0 || cred.uid!=geteuid()) {
            close(fd); usleep(1000000); continue;
        }
        pthread_mutex_lock(&lock);
        live_fd=fd;
        if(!atomic_load(&running))shutdown(fd,SHUT_RDWR);
        pthread_mutex_unlock(&lock);
        provider_ready=false;
        cp_receive_fd(fd,handle_frame,NULL);
        provider_ready=false;
        release_projection();
        pthread_mutex_lock(&lock);
        live_fd=-1;
        close(fd);
        pthread_mutex_unlock(&lock);
        if(atomic_load(&running))usleep(250000);
    }
    return NULL;
}
void rpi_carplay_start(void) {
    const char *configured=getenv("VESC_CARPLAY_SOCKET");
    if(started || !configured || configured[0]!='/' || strlen(configured)>=sizeof path)return;
    strcpy(path,configured);
    atomic_store(&running,true);
    if(pthread_create(&worker,NULL,receive_worker,NULL)==0)started=true;
    else atomic_store(&running,false);
}
void rpi_carplay_stop(void) {
    if(!started)return;
    atomic_store(&running,false);
    pthread_mutex_lock(&lock);
    if(live_fd>=0)shutdown(live_fd,SHUT_RDWR);
    pthread_mutex_unlock(&lock);
    pthread_join(worker,NULL);
    started=false;
}
bool rpi_carplay_is_connected(void){return atomic_load(&connected);}
