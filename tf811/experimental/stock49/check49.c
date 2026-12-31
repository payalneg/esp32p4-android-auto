#define _GNU_SOURCE
#include <stdlib.h>
#include <stdio.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <pty.h>
#include <poll.h>
#define TF811_STOCK_LIBC 1
#include "rf_control_bench.h"
#include "cp_receiver.h"
#include "cp_wire.h"
static int master[4],n;
static pid_t children[5];
static void start(const char *file,const char *opt){
 int m,s;
 if(openpty(&m,&s,NULL,NULL,NULL)) {perror("openpty");exit(2);}
 pid_t parent=getpid(),p=fork();
 if(p<0)exit(3);
 if(!p){
  prctl(PR_SET_PDEATHSIG,SIGKILL);
  if(getppid()!=parent)_exit(2);
  close(m);dup2(s,1);dup2(s,2);close(s);
  struct rlimit lim={524288,524288};setrlimit(RLIMIT_FSIZE,&lim);
  execl(file,file,opt,"/tmp/cp.sock",NULL);perror(file);_exit(127);
 }
 close(s);fcntl(m,F_SETFD,FD_CLOEXEC);
 master[n]=m;children[n++]=p;
}
static void received(uint32_t type,const uint8_t *p,size_t size,void *user){
 (void)user;
 if(type==CP_WIRE_SESSION && size==8)printf("TF49: state=%u device=%u\n",cp_get_u32(p),cp_get_u32(p+4));
 static int first;
 if(type==CP_WIRE_VIDEO && !first++)puts("TF49: first video packet");
}
static void watch(int ticks,int rf){
 static const char *const markers[]={"TF49 wifi rc=0","cmd_wifi_info_handle","zbt_init_request_send","bonjour_start","ip_link_wait_client","init_session_2 in","activation failed","iAP2","airplay_start","bt_io_enable","UartDrv_Configure opening /dev/ttyS2:115200 success","Download firmware Over","libzbt_init end","not find client buffer","client buffer is now allow","g_bBtInitFlag == FALSE","MESSAGE_ZBT_INIT_INFO","wait_4_p2p_ready","session init send rc=0","Error loading shared library","Error relocating","platform_init fail","open /dev/ptmx error","Check Cur 8821 Ic Success"};
 static unsigned seen;
 static char tail[4][129];
 for(int t=0;t<ticks;t++){
  for(int i=0;i<n;i++){
   char buf[4225];struct pollfd f={master[i],POLLIN,0};
   if(poll(&f,1,0)<=0)continue;
   strcpy(buf,tail[i]);size_t k=strlen(buf);
   int r=read(f.fd,buf+k,4096);if(r<=0)continue;
   for(int a=0;a<r;a++)if(!buf[k+a])buf[k+a]=' ';
   buf[k+r]=0;
   for(unsigned j=0;j<sizeof markers/sizeof *markers;j++)
    if(!(seen&(1u<<j))&&strstr(buf,markers[j])){seen|=1u<<j;printf("TF49: %s\n",markers[j]);}
   strcpy(tail[i],buf+(k+r>128?k+r-128:0));
  }
  if(rf>=0){char tmp[128];(void)read(rf,tmp,sizeof tmp);}
  usleep(20000);
 }
}
int main(void){
 setbuf(stdout,NULL);
 if(!access("/dev/mtd0",F_OK)||access("/sys/devices/virtual/misc/sunxi-zy3959/zy3959-ctrl/zy_data",R_OK)||access("/dev/ttyS2",F_OK))return 1;
 start("/usr/bin/gocsdk",NULL);watch(35,-1);
 int rf=rf_start();printf("TF49: rf_open=%d\n",rf>=0);
 watch(45,rf);start("/usr/bin/mdnsd",NULL);start("/usr/bin/z-link",NULL);
 watch(100,rf);start(access("/tmp/bridgewifi",X_OK)==0?"/tmp/bridgewifi":"/usr/bin/bridge49","--sdk");watch(20,rf);
 pid_t reader=fork();
 if(!reader){prctl(PR_SET_PDEATHSIG,SIGKILL);int s=cp_connect_local("/tmp/cp.sock");if(s<0)_exit(1);puts("TF49: PAL connected");cp_receive_fd(s,received,NULL);_exit(0);}
 if(reader>0)children[n]=reader;
 watch(9000,rf);
 for(int j=n;j>=0;j--)if(children[j]>0){
  int st=0;if(!waitpid(children[j],&st,WNOHANG)){kill(children[j],SIGKILL);waitpid(children[j],&st,0);}
 }
 puts("TF49: bench finished");return 0;
}
