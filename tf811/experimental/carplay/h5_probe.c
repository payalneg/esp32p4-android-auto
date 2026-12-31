/* Bench-only H5 SYNC: no pairing, HCI commands or persistent writes. */
#define _DEFAULT_SOURCE
#include <termios.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <string.h>
int main(void) {
    if (!access("/sys/class/bluetooth/hci0",F_OK)) return 3;
    int fd=open("/dev/ttyS2",O_RDWR|O_NOCTTY|O_NONBLOCK);
    if(fd<0 || ioctl(fd,TIOCEXCL)<0){perror("UART2");return 2;}
    struct termios orig,t;
    if(tcgetattr(fd,&orig))return 2;
    t=orig;cfmakeraw(&t);t.c_cflag|=CLOCAL|CREAD;
    t.c_cflag&=~(CRTSCTS|PARODD); t.c_cflag|=PARENB;
    cfsetispeed(&t,B115200);cfsetospeed(&t,B115200);
    if(tcsetattr(fd,TCSANOW,&t))return 2;
    unsigned char sync[]={0xc0,0,0x2f,0,0xd0,1,0x7e,0xc0},resp[]={0,0x2f,0,0xd0,2,0x7d,0xc0};
    unsigned char b[256];size_t used=0;int ok=0;
    for(int i=0;i<8 && !ok;i++){
        if(write(fd,sync,sizeof sync)!=sizeof sync)break;
        usleep(150000);
        ssize_t n=read(fd,b+used,sizeof b-used);
        if(n>0)used+=n;
        for(size_t j=0;j+sizeof resp<=used;j++)if(!memcmp(b+j,resp,sizeof resp))ok=1;
    }
    tcsetattr(fd,TCSANOW,&orig);ioctl(fd,TIOCNXCL);close(fd);
    printf("H5 SYNC response=%d bytes=%zu\n",ok,used);
    return !ok;
}
