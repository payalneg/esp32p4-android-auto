#define _DEFAULT_SOURCE
#include <sys/mount.h>
#include <fcntl.h>
#include <termios.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include <dirent.h>
#include <string.h>
#include <poll.h>
static void status(void){
 DIR *d=opendir("/sys/class/udc"); if(!d)return;
 struct dirent *e;
 static char last[128];
 while((e=readdir(d))){
  if(e->d_name[0]=='.')continue;
  char a[40]={0},b[40]={0},s[128];
  int fd=openat(dirfd(d),e->d_name,O_RDONLY|O_DIRECTORY);
  int f=openat(fd,"state",O_RDONLY); if(f>=0){(void)!read(f,a,39);close(f);}
  f=openat(fd,"current_speed",O_RDONLY); if(f>=0){(void)!read(f,b,39);close(f);}
  close(fd); a[strcspn(a,"\n")]=0; b[strcspn(b,"\n")]=0;
  snprintf(s,sizeof s,"%s %s",a,b);
  if(strcmp(last,s)){printf("USB31 %s\n",s);strcpy(last,s);}
 }
 closedir(d);
}
int main(void){
 mount("devtmpfs","/dev","devtmpfs",0,NULL);
 mount("sysfs","/sys","sysfs",0,NULL);
 int c=open("/dev/console",O_RDWR|O_NOCTTY); if(c>=0){for(int i=0;i<3;i++)dup2(c,i);}
 setbuf(stdout,NULL);
 puts("USB31 init: CDC ACM raw echo only");
 unsigned long total=0; int ready=0;
 for(;;){
  status();
  int f=open("/dev/ttyGS0",O_RDWR|O_NOCTTY|O_NONBLOCK);
  if(f<0){sleep(1);continue;}
  struct termios t;
  if(tcgetattr(f,&t)<0){close(f);usleep(100000);continue;}
  cfmakeraw(&t);t.c_cflag|=CLOCAL|CREAD;
  if(tcsetattr(f,TCSANOW,&t)<0){close(f);usleep(100000);continue;}
  if(!ready){puts("USB31 ttyGS0 ready");ready=1;}
  fcntl(f,F_SETFL,0);
  struct pollfd p={f,POLLIN,0};
  for(;;){
   int r=poll(&p,1,300);
   if(!r){status();continue;}
   if(r<0||!(p.revents&POLLIN))break;
   char buf[4096];ssize_t n=read(f,buf,sizeof buf);
   if(n<=0)break;
   ssize_t i=0;
   while(i<n){ssize_t w=write(f,buf+i,n-i);if(w<=0)break;i+=w;}
   if(i<n)break;
   unsigned long old=total;total+=n;
   if(!old||old/1048576!=total/1048576)printf("USB31 echo bytes=%lu\n",total);
  }
  close(f);usleep(50000);
 }
}