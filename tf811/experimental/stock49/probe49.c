#define _GNU_SOURCE
#include <linux/capability.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <linux/watchdog.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include "cp_receiver.h"
#define main bridge_main
#include "../carplay/tf811_zlink.c"
#undef main
static unsigned frames;
static void count_cb(uint32_t type,const uint8_t *p,size_t n,void *u){
 (void)u;
 if(type==CP_WIRE_SESSION)printf("PROBE session %u/%u\n",cp_get_u32(p),cp_get_u32(p+4));
 if(type==CP_WIRE_STATUS)puts("PROBE sdk ready");
 if(type==CP_WIRE_READY)printf("PROBE ready %d\n",p[0]);
 if(type==CP_WIRE_VIDEO && (++frames<=3||frames%100==0))printf("PROBE packets %u length %u\n",frames,(unsigned)n);
}
int main(int argc,char **argv){
 if(prctl(PR_CAPBSET_DROP,CAP_SYS_ADMIN,0,0,0)||prctl(PR_CAPBSET_DROP,CAP_MKNOD,0,0,0)||prctl(PR_CAPBSET_DROP,CAP_SYS_BOOT,0,0,0))return 111;
 if(argc==2&&!strcmp(argv[1],"restore")){execl("/usr/bin/sdvcam","/usr/bin/sdvcam",NULL);return 127;}
 if(argc==3&&!strcmp(argv[1],"handoff")){
  int old=atoi(argv[2]);char file[80],name[32]={0};
  if(old<2)return 5;
  snprintf(file,sizeof file,"/proc/%d/comm",old);
  FILE *fp=fopen(file,"r");
  if(!fp||!fgets(name,sizeof name,fp)||strcmp(name,"sdvcam\n"))return 6;
  fclose(fp);
  if(kill(old,SIGTERM))return 7;
  int wd=-1;
  for(int i=0;i<1500;i++){
   if(wd<0)wd=open("/dev/watchdog",O_WRONLY|O_CLOEXEC);
   if(wd>=0 && !(i%10))ioctl(wd,WDIOC_KEEPALIVE,0);
   if(kill(old,0)<0 && errno==ESRCH)break;
   usleep(10000);
  }
  if(kill(old,0)==0){
   if(wd<0)return 8;
   /* Do not race an older client still draining its display resources. */
   while(kill(old,0)==0 && !ioctl(wd,WDIOC_KEEPALIVE,0))usleep(100000);
  }
  if(wd>=0&&ioctl(wd,WDIOC_KEEPALIVE,0)==0){
   pid_t child=fork();
   if(child==0){close(wd);execl(argv[0],argv[0],"probe",NULL);_exit(127);}
   if(child>0){
    for(int i=0;i<155;i++){
     if(waitpid(child,NULL,WNOHANG)!=0){child=0;break;}
     if(ioctl(wd,WDIOC_KEEPALIVE,0))break;
     usleep(100000);
    }
    if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
   }
  }
  if(wd>=0)close(wd);
  fprintf(stderr,"PROBE restoring OEM\n");
  execl("/usr/bin/sdvcam","/usr/bin/sdvcam",NULL);return 127;
 }
 if(argc!=2||strcmp(argv[1],"probe"))return 2;
 char path[64];snprintf(path,sizeof path,"/tmp/cptest-%d.sock",getpid());
 setbuf(stdout,NULL);
 pid_t owner=getpid(),c=fork();
 if(c<0)return 3;
 if(!c){
  if(prctl(PR_SET_PDEATHSIG,SIGKILL)||getppid()!=owner)_exit(3);
  char *args[]={"bridge","--sdk",path,NULL};
  _exit(bridge_main(3,args));
 }
 int fd=-1;
 for(int i=0;i<60&&fd<0;i++){usleep(50000);fd=cp_connect_local(path);}
 if(fd>=0){unlink(path);alarm(35);cp_receive_fd(fd,count_cb,NULL);alarm(0);close(fd);}
 kill(c,SIGKILL);waitpid(c,NULL,0);unlink(path);return frames?0:4;
}
