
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
 struct hci_filter f={.type_mask=(1<<1)|(1<<4),.event_mask={(1<<3)|(1<<4)|(1<<5)|(1<<6)|(1<<8),1U<<30}};
 if(fd<0||setsockopt(fd,SOL_HCI,HCI_FILTER,&f,sizeof f)||bind(fd,(void*)&a,sizeof a)){perror("monitor");return 1;}
 setbuf(stdout,NULL);puts("listening 10 min (event codes only)");
 struct pollfd p={fd,POLLIN,0}; unsigned char b[260];time_t start=time(NULL);
 while(time(NULL)-start<600 && poll(&p,1,1000)>=0){
 if(!(p.revents&POLLIN))continue;
 int n=read(fd,b,sizeof b);if(n<4)continue; long t=time(NULL)-start;
 if(b[0]==1){
 int op=u(b+1);
 if(op==0x405||op==0x200d||op==0x2043)printf("%ld local connect op=%04x\n",t,op);
 if(op==0x406&&n>=7)printf("%ld local disconnect h=%d reason=%02x\n",t,u(b+4),b[6]);
 }else if(b[0]==4){
 if(b[1]==4)printf("%ld incoming Classic\n",t);
 if(b[1]==0x3e&&n>=8&&(b[3]==1||b[3]==10))printf("%ld LE status=%02x h=%d local=%s\n",t,b[4],u(b+5),b[7]?"peripheral":"central");
 if(n>=7&&(b[1]==5||b[1]==8))printf("%ld %s status=%02x h=%d detail=%02x\n",t,b[1]==5?"disconnect":"encryption",b[3],u(b+4),b[6]);
 if(n>=6&&(b[1]==3||b[1]==6))printf("%ld %s status=%02x h=%d\n",t,b[1]==3?"Classic":"auth",b[3],u(b+4));
 }
 }return 0;
}
