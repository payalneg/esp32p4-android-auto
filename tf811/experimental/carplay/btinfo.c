#include <linux/gpio.h>
#include <linux/serial.h>
#include <sys/ioctl.h>
#include <stdio.h>
#include <fcntl.h>
int main(){
 int fd=open("/dev/gpiochip0",O_RDONLY); struct gpiochip_info c={0};
 if(ioctl(fd,GPIO_GET_CHIPINFO_IOCTL,&c)==0)for(int n=0;n<c.lines;n++){
 struct gpio_v2_line_info l={.offset=n};
 if(!ioctl(fd,GPIO_V2_GET_LINEINFO_IOCTL,&l)&& (n==135||n==137))printf("%d %s %s flags=%llx\n",n,l.name,l.consumer,l.flags);}
 int s=open("/dev/ttyS2",O_RDONLY|O_NONBLOCK|O_NOCTTY);struct serial_icounter_struct t={0};
 if(!ioctl(s,TIOCGICOUNT,&t))printf("rx=%d tx=%d parity=%d frame=%d\n",t.rx,t.tx,t.parity,t.frame);
 else perror("counter");
}
