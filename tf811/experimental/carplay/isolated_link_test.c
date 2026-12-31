#define _GNU_SOURCE
#include <stdio.h>
#include <sched.h>
#include "cp_receiver.h"
#include "cp_wire.h"
static int idle,status,unexpected,transition;
static void received(uint32_t type,const uint8_t *p,size_t n,void *opaque){
 (void)opaque;
 if(type==CP_WIRE_STATUS)status++;
 if(type==CP_WIRE_SESSION && n==8){
  fprintf(stderr,"PAL state=%u phone=%u\n",cp_get_u32(p),cp_get_u32(p+4));
  if(idle && cp_get_u32(p)!=0 && !cp_get_u32(p+4))transition=1;
  idle+=!cp_get_u32(p)&&!cp_get_u32(p+4);
 }
 if(type==CP_WIRE_VIDEO || (type==CP_WIRE_READY && n && p[0]))unexpected++;
}
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <net/if.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <grp.h>
#include <sys/prctl.h>
static void check(int n){if(n<0){perror("bench");exit(1);}}
static pid_t spawn(const char *file,const char *arg){
 pid_t p=fork();check(p);
 if(!p){
  check(setpgid(0,0));check(prctl(PR_SET_PDEATHSIG,SIGKILL));
  execl(file,file,arg,"/tmp/cp.sock",(char*)NULL);perror(file);_exit(127);
 }
 return p;
}
int main(void){
 check(unshare(CLONE_NEWNET));
 int fd=socket(AF_INET,SOCK_DGRAM,0);check(fd);
 struct ifreq i={.ifr_name="lo"};
 check(ioctl(fd,SIOCGIFFLAGS,&i));i.ifr_flags|=IFF_UP;check(ioctl(fd,SIOCSIFFLAGS,&i));close(fd);
 check(chroot("/tmp/cplink"));check(chdir("/"));
 struct rlimit lim={131072,131072};check(setrlimit(RLIMIT_FSIZE,&lim));
 check(setgroups(0,NULL));check(setgid(65534));check(setuid(65534));
 check(prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0));
 signal(SIGPIPE,SIG_IGN);
 clearenv();setenv("LD_LIBRARY_PATH","/lib",1);
#ifdef TF811_BT_BENCH
 /* Only on the separate UART2 DTB with BlueZ stopped, no network or flash. */
 if(access("/dev/ttyS2",R_OK|W_OK) || access("/dev/ptmx",R_OK|W_OK))return 3;
 pid_t bt=spawn("/bin/gocsdk",NULL);
 sleep(2);
#endif
 pid_t z=spawn("/bin/z-link",NULL);sleep(2);
 unlink("/tmp/cp.sock");
 pid_t c=spawn("/bin/tf811_zlink","--sdk");
 int sock=-1;
 for(int k=0;k<30 && sock<0;k++){usleep(50000);sock=cp_connect_local("/tmp/cp.sock");}
 if(sock>=0){
  struct timeval tv={.tv_sec=3};
  check(setsockopt(sock,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof tv));
  cp_receive_fd(sock,received,NULL);close(sock);
 }
 fprintf(stderr,"PAL status=%d idle=%d unexpected=%d\n",status,idle,unexpected);
 pid_t ids[]={c,z
#ifdef TF811_BT_BENCH
 ,bt
#endif
 };
 for(size_t j=0;j<sizeof(ids)/sizeof(ids[0]);j++){
  int s=0;pid_t p=ids[j];
  int rc=waitpid(p,&s,WNOHANG);
  fprintf(stderr,"bench %s alive=%d status=%d\n",j==2?"gocsdk":j?"server":"client",rc==0,s);
  if(!rc){kill(-p,SIGTERM);usleep(150000);kill(-p,SIGKILL);waitpid(p,&s,0);}
 }
#ifdef TF811_ISOLATED_BENCH
 fprintf(stderr,"PAL nonidle=%d (not a pairing test)\n",transition);
 if(!transition)return 2;
#endif
 return !(idle&&status&&!unexpected);
}