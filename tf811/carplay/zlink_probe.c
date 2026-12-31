/* TF811 ZLink ABI probe. Uses only OEM libraries on owner's device. */
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <stdint.h>
static volatile sig_atomic_t running=1;
static void on_sig(int sig){(void)sig;running=0;}
static void state_cb(int state,int phone,void *user){(void)user;fprintf(stderr,"TF811_CP session state=%d phone=%d\n",state,phone);}
static void video_cb(char *data,int n,void *info,void *user){(void)info;(void)user;static unsigned frames=0;if(data&&n>0&&++frames%60==1)fprintf(stderr,"TF811_CP video packet=%d bytes (%u packets)\n",n,frames);}
static void log_cb(int code,char *msg,void *user){(void)user;fprintf(stderr,"TF811_CP log %d: %.160s\n",code,msg?msg:"");}
static const char *names[]={"libzlink_init","libzlink_deinit","libzlink_session_state_cb_init","libzlink_video_data_cb_init","libzlink_log_cb_init","libzlink_check_ready","libzlink_init_session_2","libzlink_touch_event","libzlink_video_focus","libzlink_cp_video_focus","libzlink_cp_mode_set","libzlink_main_data_cb_init","libzlink_mic_data","libzlink_wifi_info",NULL};
int main(int argc,char **argv){
  setvbuf(stderr,NULL,_IONBF,0);
  void *lib=dlopen("libzlink.so",RTLD_NOW|RTLD_LOCAL);
  if(!lib){fprintf(stderr,"TF811_CP dlopen: %s\n",dlerror());return 2;}
  int missing=0;for(int i=0;names[i];i++){void *p=dlsym(lib,names[i]);fprintf(stderr,"TF811_CP %s %s\n",p?"OK":"MISSING",names[i]);missing+=!p;}
  if(missing||argc<2||strcmp(argv[1],"--client")){dlclose(lib);return missing?3:0;}
  /* Registration ABI confirmed from factory library; opaque user storage is 8 bytes in factory frontend. No session/activation parameters guessed. */
  void *(*init)(void*)=(void*(*)(void*))dlsym(lib,"libzlink_init");
  void (*deinit)(void*)=(void(*)(void*))dlsym(lib,"libzlink_deinit");
  void (*reg_state)(void(*)(int,int,void*))=(void*)dlsym(lib,"libzlink_session_state_cb_init");
  void (*reg_video)(void(*)(char*,int,void*,void*))=(void*)dlsym(lib,"libzlink_video_data_cb_init");
  void (*reg_log)(void(*)(int,char*,void*))=(void*)dlsym(lib,"libzlink_log_cb_init");
  uint32_t ctx[2]={0};
  reg_state(state_cb);reg_video(video_cb);reg_log(log_cb);
  void *handle=init(ctx);if(!handle){fprintf(stderr,"TF811_CP init failed\n");return 4;}
  fprintf(stderr,"TF811_CP client initialized\n");signal(SIGINT,on_sig);signal(SIGTERM,on_sig);
  for(int i=0;i<30&&running;i++){sleep(1);}
  deinit(handle);dlclose(lib);return 0;
}

