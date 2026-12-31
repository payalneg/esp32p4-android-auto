/* Peer-filtered HCI monitor; optional explicit single-link interval change. */
#include <bluetooth/bluetooth.h>
#include <bluetooth/hci.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
static unsigned le16(const unsigned char *p){return p[0]|(p[1]<<8);}
static double ts(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;}
static int find_conn(const char *mac) {
  unsigned u[6]; if(sscanf(mac,"%x:%x:%x:%x:%x:%x",&u[5],&u[4],&u[3],&u[2],&u[1],&u[0])!=6)return -1;
  int fd=socket(AF_BLUETOOTH,SOCK_RAW,BTPROTO_HCI);
  if(fd<0){perror("HCI raw socket");return -1;}
  struct hci_conn_list_req *req=calloc(1,sizeof(*req)+32*sizeof(struct hci_conn_info));
  if(!req){close(fd);return -1;}
  req->dev_id=0;req->conn_num=32;
  if(ioctl(fd,HCIGETCONNLIST,req)<0){perror("HCIGETCONNLIST");free(req);close(fd);return -1;}
  int handle=-1;
  for(unsigned i=0;i<req->conn_num;i++){
    int same=1;for(int j=0;j<6;j++)if(req->conn_info[i].bdaddr.b[j]!=u[j])same=0;
    if(same){
      if(!req->conn_info[i].out || req->conn_info[i].type!=0x80){fprintf(stderr,"Not outgoing LE link\n");break;}
      handle=req->conn_info[i].handle;break;
    }
  }
  free(req);close(fd);return handle;
}
static int request_interval(unsigned handle){
 int fd=socket(AF_BLUETOOTH,SOCK_RAW,BTPROTO_HCI);
 if(fd<0){perror("HCI raw");return -1;}
 struct sockaddr_hci a={.hci_family=AF_BLUETOOTH,.hci_dev=0,.hci_channel=HCI_CHANNEL_RAW};
 if(bind(fd,(void*)&a,sizeof a)<0){perror("raw bind");close(fd);return -1;}
 // HCI LE Connection Update 0x2013. 1.25ms interval units, 10ms supervision.
 // No preference for connection-event length. Request only this live handle.
 unsigned char c[]={1,0x13,0x20,14, handle&255,handle>>8,12,0,16,0,0,0,0x90,1,0,0,0,0};
 ssize_t n=send(fd,c,sizeof c,0);
 if(n!=(ssize_t)sizeof c){perror("HCI interval request");close(fd);return -1;}
 close(fd);return 0;
}
int main(int argc,char **argv){
 if(argc<2){fprintf(stderr,"usage: %s PEER-MAC [seconds]\n",argv[0]);return 2;}
 int handle=find_conn(argv[1]);if(handle<0){fprintf(stderr,"peer not found\n");return 1;}
 printf("PEER_HANDLE %d\n",handle);
 int fd=socket(AF_BLUETOOTH,SOCK_RAW,BTPROTO_HCI);if(fd<0){perror("monitor socket");return 1;}
 struct sockaddr_hci a={.hci_family=AF_BLUETOOTH,.hci_dev=HCI_DEV_NONE,.hci_channel=HCI_CHANNEL_MONITOR};
 if(bind(fd,(void*)&a,sizeof a)<0){perror("monitor bind");close(fd);return 1;}
 const double start=ts(),end=start+(argc>=3?atoi(argv[2]):20);
 if(argc==4){
   if(strcmp(argv[3],"--interval-15-20")){fprintf(stderr,"Invalid option\n");close(fd);return 2;}
   if(find_conn(argv[1])!=handle){fprintf(stderr,"Peer changed\n");close(fd);return 1;}
   if(request_interval((unsigned)handle)<0){close(fd);return 1;}
   printf("REQUEST interval 15-20ms latency 0 timeout 4000ms\n");
 }
 unsigned char b[4096];struct pollfd p={fd,POLLIN,0};
 while(ts()<end){
  if(poll(&p,1,100)<=0)continue;
  ssize_t n=recv(fd,b,sizeof b,0);if(n<6)continue;
  unsigned op=le16(b),index=le16(b+2),len=le16(b+4);
  if(index!=0||n<6+len)continue;
  const unsigned char *x=b+6;double t=1000*(ts()-start);
  if((op==4||op==5)&&len>=4&&(le16(x)&0xfff)==(unsigned)handle){
    unsigned pb=(le16(x)>>12)&3;
    // Only metadata, not payload: L2CAP CID, ATT opcode, bytes on wire.
    unsigned cid=(pb!=1&&len>=8)?le16(x+6):0, att=(cid==4&&len>=9)?x[8]:0;
    printf("%.3f %s len=%u pb=%u cid=%u att=0x%02x\n",t,op==4?"ACL_TX":"ACL_RX",le16(x+2),pb,cid,att);
  } else if(op==3&&len>=3&&x[0]==0x13){
    for(unsigned i=0;i<x[2]&&3+4*i+4<=len;i++)
     if((le16(x+3+4*i)&0xfff)==(unsigned)handle)printf("%.3f COMPLETED %u\n",t,le16(x+5+4*i));
  } else if(op==3&&len>=6&&x[0]==0x0f&&le16(x+4)==0x2013){
    printf("%.3f LE_UPDATE_COMMAND_STATUS %u\n",t,x[2]);
  } else if(op==3&&len>=12&&x[0]==0x3e&&x[2]==3&&le16(x+4)==(unsigned)handle){
    printf("%.3f LE_UPDATE status=%u interval_ms=%.2f latency=%u timeout_ms=%u\n",t,x[3],1.25*le16(x+6),le16(x+8),10*le16(x+10));
  }
  fflush(stdout);
 }
 close(fd);return 0;
}
