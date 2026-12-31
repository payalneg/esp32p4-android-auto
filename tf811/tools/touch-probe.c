#include <stdio.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <linux/gpio.h>
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
static void dump(const char *tag, unsigned reg, int rc, const uint8_t *b, int n) {
 printf("%s 0x%02x rc=%d",tag,reg,rc); if(rc<0) printf(" %s",strerror(errno)); else for(int i=0;i<n;i++) printf(" %02x",b[i]); puts("");
}
int main(void) {
 int g=open("/dev/gpiochip0",O_RDONLY), i=open("/dev/i2c-0",O_RDWR); if(g<0||i<0){perror("open");return 1;}
 struct gpio_v2_line_request r={0}; r.num_lines=1;r.offsets[0]=103; r.config.flags=GPIO_V2_LINE_FLAG_OUTPUT; r.config.num_attrs=1; r.config.attrs[0].attr.id=GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES; r.config.attrs[0].attr.values=0; r.config.attrs[0].mask=1; strcpy(r.consumer,"tf811-touch-probe");
 if(ioctl(g,GPIO_V2_GET_LINE_IOCTL,&r)<0){perror("PD7 request");return 2;} usleep(30000);
 struct gpio_v2_line_values d={.bits=1,.mask=1}; if(ioctl(r.fd,GPIO_V2_LINE_SET_VALUES_IOCTL,&d)<0){perror("PD7 deassert");return 3;} usleep(300000);
 if(ioctl(i,I2C_SLAVE,0x55)<0){perror("I2C_SLAVE");return 4;}
 uint8_t regs[]={0,1,4,5,9,0x0c,0x10,0x14,0xf4}; int lens[]={1,1,4,4,1,4,4,14,4};
 for(int k=0;k<9;k++) {uint8_t reg=regs[k],b[32]={0xaa};int n=lens[k];memset(b,0xaa,sizeof b); uint8_t addr[2]={0,reg}; struct i2c_msg msg[2]={{.addr=0x55,.len=2,.buf=addr},{.addr=0x55,.flags=I2C_M_RD,.len=n,.buf=b}};struct i2c_rdwr_ioctl_data x={.msgs=msg,.nmsgs=2};int rc=ioctl(i,I2C_RDWR,&x);dump("combined",reg,rc,b,n);memset(b,0xaa,sizeof b);rc=write(i,addr,2);if(rc==2){usleep(3000);rc=read(i,b,n);}dump("separate",reg,rc,b,n); }
 close(i);close(r.fd);close(g);return 0;
}


