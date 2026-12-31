#include <bluetooth/bluetooth.h>
#include <bluetooth/hci.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <poll.h>
#include <stdint.h>
static int u(const unsigned char *b){return b[0]+256*b[1];}
int main(void){
 int fd=socket(AF_BLUETOOTH,SOCK_RAW,BTPROTO_HCI);
 struct sockaddr_hci a={.hci_family=AF_BLUETOOTH,.hci_dev=0,.hci_channel=HCI_CHANNEL_RAW};
 struct hci_filter f={.type_mask=(1<<2)|(1<<4),.event_mask={(1<<3)|(1<<4)|(1<<5)|(1<<6)|(1<<8),1U<<30}};
 if(fd<0||setsockopt(fd,SOL_HCI,HCI_FILTER,&f,sizeof f)||bind(fd,(void*)&a,sizeof a)){perror("monitor");return 1;}
 setbuf(stdout,NULL);puts("ATT timing only");
 struct pollfd p={fd,POLLIN,0}; unsigned char b[1100];time_t start=time(NULL);
 for(int count=0;count<2000&&time(NULL)-start<420&&poll(&p,1,1000)>=0;){
 if(!(p.revents&POLLIN))continue;
 int n=read(fd,b,sizeof b);if(n<4)continue; long t=time(NULL)-start;
 if(b[0]==2&&n>=10&&(u(b+1)&0x3000)!=0x1000){
 int h=u(b+1)&4095,cid=u(b+7),op=b[9];
 if(cid==4&&op!=0x1b&&op!=0x52){
 printf("%ld h%d ATT %02x len%d",t,h,op,u(b+5));
 if((op==0xa||op==0x12||op==0xc)&&n>=12)printf(" attr=%04x",u(b+10));
 if(op==1&&n>=14)printf(" err=%02x",b[13]);
 puts("");count++;
 }else if(cid==6&&(op==1||op==2||op==5||op==11)){printf("%ld h%d SMP %02x\n",t,h,op);count++;}
 }else if(b[0]==4){
 if(b[1]==4)printf("%ld incoming Classic\n",t);
 if(b[1]==0x3e&&n>=8&&(b[3]==1||b[3]==10))printf("%ld LE status=%02x h=%d local=%s\n",t,b[4],u(b+5),b[7]?"peripheral":"central");
 if(n>=7&&(b[1]==5||b[1]==8))printf("%ld %s status=%02x h=%d detail=%02x\n",t,b[1]==5?"disconnect":"encryption",b[3],u(b+4),b[6]);
 }
 }return 0;
}