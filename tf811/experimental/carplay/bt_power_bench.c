#include <linux/gpio.h>
#include <poll.h>
#include <sys/stat.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/wait.h>
int main(int argc,char **argv){
 if(argc!=2||!access("/sys/class/bluetooth/hci0",F_OK))return 2;
 int fd=open("/dev/gpiochip0",O_RDONLY);
 struct gpio_v2_line_request req={.offsets={135},.consumer="tf811-bt-test",.num_lines=1,.config={.flags=GPIO_V2_LINE_FLAG_OUTPUT}};
 if(ioctl(fd,GPIO_V2_GET_LINE_IOCTL,&req)){perror("PE7");return 3;}
 usleep(250000);
 struct gpio_v2_line_values v={.bits=1,.mask=1};
 if(ioctl(req.fd,GPIO_V2_LINE_SET_VALUES_IOCTL,&v))return 4;
 usleep(600000);
 const char *path="/tmp/cplink/sys/devices/virtual/misc/sunxi-bt/rf-ctrl/bt_en";
 if(mkfifo(path,0600)<0 && errno!=EEXIST)return 7;
 int pipefd=open(path,O_RDWR|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
 struct stat st;
 if(pipefd<0||fstat(pipefd,&st)||!S_ISFIFO(st.st_mode)||fchown(pipefd,65534,65534))return 8;
 int p=fork();if(!p){execl(argv[1],argv[1],NULL);_exit(127);}
 int s;if(p<0)return 5;
 struct pollfd f={.fd=pipefd,.events=POLLIN};
 while(1){
  int w=waitpid(p,&s,WNOHANG);
  if(w==p)break;
  if(w<0 && errno!=EINTR)return 9;
  if(poll(&f,1,50)>0){
   char b[16];int n=read(pipefd,b,sizeof b);
   for(int i=0;i<n;i++)if(b[i]=='0'||b[i]=='1'){
    v.bits=b[i]-'0';
    int rc=ioctl(req.fd,GPIO_V2_LINE_SET_VALUES_IOCTL,&v);
    fprintf(stderr,"PE7 value=%d rc=%d\n",b[i]-'0',rc);
   }
  }
 }
 close(pipefd);
 v.bits=0;ioctl(req.fd,GPIO_V2_LINE_SET_VALUES_IOCTL,&v);close(req.fd);
 return WIFEXITED(s)?WEXITSTATUS(s):6;
}