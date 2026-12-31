#define _GNU_SOURCE
#include <sys/inotify.h>
#include <sys/prctl.h>
#include <linux/capability.h>
#include <pty.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <poll.h>
#include <sys/wait.h>
#include <signal.h>
#include <fcntl.h>
static int fds[4],num;
static pid_t pid[4];
static void start(const char *file){
 int m,s;if(openpty(&m,&s,NULL,NULL,NULL))exit(2);
 pid_t p=fork();if(p<0)exit(3);
 if(!p){
  prctl(PR_SET_PDEATHSIG,SIGKILL);
  if(prctl(PR_CAPBSET_DROP,CAP_SYS_ADMIN,0,0,0)||prctl(PR_CAPBSET_DROP,CAP_MKNOD,0,0,0)||prctl(PR_CAPBSET_DROP,CAP_SYS_BOOT,0,0,0))_exit(111);
  close(m);dup2(s,1);dup2(s,2);close(s);
  if(!strcmp(file,"/usr/bin/z-link")) signal(SIGPIPE,SIG_IGN);
  execl(file,file,NULL);_exit(127);
 }
 close(s);fcntl(m,F_SETFD,FD_CLOEXEC);fds[num]=m;pid[num]=p;
 printf("TF49: launch %s\n",file);num++;
}
static const char *markers[]={"libzlink_init_session_2 in","libzlink_wifi_info in","Download firmware Over","libzbt_init end","zlink_auth fail","ICP auth fail","MESSAGE_ZBT_INIT_INFO","ip_link_wait_client","CarPlayModeStart","session_state = 2,","session_state = 12,","session_state = 3, current_device = 5","session_state = 4, current_device = 5","session_state = 3, current_device = 16","Error relocating","Error loading shared library","AP-ENABLED","platform_init fail","Check Cur 8821 Ic","UartDrv_Configure opening","not find client buffer","init bt start","wait run hostapd done","segmentation fault","iAP2 SYN","start the IP link advertiser","get framebuffer","init mpp fail","set disp mode fail","bind failed"};
int main(void){
 setbuf(stdout,NULL);
 int in=inotify_init1(IN_NONBLOCK|IN_CLOEXEC);
 if(in>=0 && inotify_add_watch(in,"/dev/mtdblock6",IN_OPEN|IN_ACCESS)>=0)puts("TF49: private watch ready");
 start("/usr/bin/sdvcam");
 char tail[4][129]={{0}};unsigned seen=0;int opened=0;
 for(unsigned t=0;;t++){
  if(num==1 && (!access("/tmp/wnd.txt",F_OK)||t>=800)){
   start("/usr/bin/gocsdk");start("/usr/bin/mdnsd");start("/usr/bin/z-link");
  }
  if(!opened && in>=0){char ev[1024];if(read(in,ev,sizeof ev)>0){puts("TF49: private accessed");opened=1;}}
  for(int i=0;i<num;i++){
   if(!pid[i])continue;
   struct pollfd f={fds[i],POLLIN,0};
   if(poll(&f,1,0)>0){
    char b[4225];strcpy(b,tail[i]);int n=strlen(b);
    int r=read(f.fd,b+n,4096);if(r>0){
     for(int k=0;k<r;k++)if(!b[n+k])b[n+k]=' ';
     n+=r;b[n]=0;
     for(unsigned j=0;j<sizeof markers/sizeof *markers;j++)if(!(seen&(1u<<j))&&strstr(b,markers[j])){
      seen|=1u<<j;printf("TF49: %s\n",markers[j]);
     }
     strcpy(tail[i],b+(n>128?n-128:0));
    }
   }
   int status;
   if(waitpid(pid[i],&status,WNOHANG)>0){printf("TF49: child %d exit %d\n",i,status);pid[i]=0;}
  }
  if(t==4500)puts("TF49: observation complete");
  usleep(10000);
 }
}
