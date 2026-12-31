#include "cp_receiver.h"
#include "cp_wire.h"
#include <assert.h>
#include <stdio.h>
#include <unistd.h>
static int count;
static void cb(uint32_t t,const uint8_t *p,size_t n,void *ctx){(void)ctx;if(t==CP_WIRE_SESSION){assert(n==8);printf("session=%u phone=%u\n",cp_get_u32(p),cp_get_u32(p+4));}else if(t==CP_WIRE_VIDEO){assert(n==6 && p[4]==0x65);printf("mock video packet: %zu bytes\n",n);}count++;}
int main(int argc,char**argv){assert(argc==2);int fd=cp_connect_local(argv[1]);assert(fd>=0);assert(cp_receive_fd(fd,cb,NULL)==0);close(fd);assert(count==2);puts("PASS: SDK sidecar IPC with mock packets");}
