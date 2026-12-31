/* UART transfer receiver: writes only a new temporary file, not a block device. */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#define BLOCK 4096
static int recv_all(int fd,void *buf,size_t n){uint8_t *p=buf;while(n){struct pollfd f={fd,POLLIN,0};int r=poll(&f,1,10000);if(r<0&&errno==EINTR)continue;if(r<=0||!(f.revents&POLLIN))return -1;ssize_t a=read(fd,p,n);if(a<0&&errno==EINTR)continue;if(a<=0)return -1;p+=a;n-=a;}return 0;}
static int write_all(int fd,const void *buf,size_t n){const uint8_t*p=buf;while(n){ssize_t a=write(fd,p,n);if(a<0&&errno==EINTR)continue;if(a<=0)return -1;p+=a;n-=a;}return 0;}
int main(int argc,char **argv){if(argc!=4||strncmp(argv[1],"/tmp/tf811-uart-",16)||strchr(argv[1]+16,'/'))return 2;char *e=NULL;unsigned long total=strtoul(argv[2],&e,10);if(!total||!e||*e||total>16*1024*1024)return 2;int speed=atoi(argv[3]);speed_t baud=speed==921600?B921600:speed==460800?B460800:speed==230400?B230400:speed==115200?B115200:0;if(!baud)return 2;
 struct termios old,raw;if(tcgetattr(0,&old)<0){perror("tcgetattr");return 3;}raw=old;cfmakeraw(&raw);cfsetispeed(&raw,baud);cfsetospeed(&raw,baud);raw.c_cc[VMIN]=1;raw.c_cc[VTIME]=0;
 int fd=open(argv[1],O_WRONLY|O_CREAT|O_TRUNC,0600);if(fd<0){perror("open");return 3;}printf("TF811_UART_READY %d\n",speed);fflush(stdout);tcdrain(1);if(tcsetattr(0,TCSANOW,&raw)<0){perror("tcsetattr");close(fd);return 3;}
 uint8_t sync=0,ack=6,buf[BLOCK];int rc=0;unsigned long done=0;if(recv_all(0,&sync,1)<0||sync!=0xa5||write_all(1,&ack,1)<0){rc=4;goto finish;}
 while(done<total){size_t n=total-done>BLOCK?BLOCK:(size_t)(total-done);if(recv_all(0,buf,n)<0||write_all(fd,buf,n)<0){rc=5;break;}done+=n;if(write_all(1,&ack,1)<0){rc=6;break;}}
 finish:close(fd);tcdrain(1);poll(NULL,0,800);tcsetattr(0,TCSANOW,&old);printf("\nTF811_UART_DONE rc=%d bytes=%lu\n",rc,done);fflush(stdout);return rc;}
