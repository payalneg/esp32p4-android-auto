/* Local transport test only: no Apple phone, credentials or OEM library required. */
#include "cp_wire.h"
#include "cp_receiver.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
static unsigned count=0;
static void cb(uint32_t type,const uint8_t *p,size_t n,void *ctx){(void)ctx; if(count==0){assert(type==CP_WIRE_SESSION && n==8 && cp_get_u32(p)==0 && cp_get_u32(p+4)==0);}else{static const uint8_t video[]={0,0,0,1,0x65,0x88};assert(type==CP_WIRE_VIDEO && n==sizeof(video) && !memcmp(p,video,n));}count++;}
static void send_frame(int fd,uint32_t type,const uint8_t *p,size_t n){uint8_t h[12];cp_put_u32(h,CP_WIRE_MAGIC);cp_put_u32(h+4,type);cp_put_u32(h+8,(uint32_t)n);assert(write(fd,h,3)==3);assert(write(fd,h+3,9)==9);assert(write(fd,p,n)==(ssize_t)n);}
int main(void){int fd[2];assert(socketpair(AF_UNIX,SOCK_STREAM,0,fd)==0);uint8_t state[8]={0};uint8_t video[]={0,0,0,1,0x65,0x88};send_frame(fd[0],CP_WIRE_SESSION,state,8);send_frame(fd[0],CP_WIRE_VIDEO,video,sizeof(video));close(fd[0]);assert(cp_receive_fd(fd[1],cb,NULL)==0);close(fd[1]);assert(count==2);assert(socketpair(AF_UNIX,SOCK_STREAM,0,fd)==0);uint8_t h[12];cp_put_u32(h,CP_WIRE_MAGIC);cp_put_u32(h+4,CP_WIRE_VIDEO);cp_put_u32(h+8,CP_WIRE_MAX+1);assert(write(fd[0],h,12)==12);close(fd[0]);assert(cp_receive_fd(fd[1],NULL,NULL)==-1);close(fd[1]);puts("PASS: session and video framing, fragmented header, oversize rejected");}
