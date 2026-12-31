#include "cp_wire.h"
#include "cp_receiver.h"
#include <assert.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>
#include <errno.h>
static int calls;
static void check(uint32_t type,const uint8_t *p,size_t n,void *ctx) {
  (void)ctx;
  assert(type==CP_WIRE_READY && n==1 && p[0]==1);
  calls++;
}
static int trial(uint8_t value,size_t len) {
  int fd[2];assert(!socketpair(AF_UNIX,SOCK_STREAM,0,fd));
  uint8_t h[12],data[2]={value,0};cp_put_u32(h,CP_WIRE_MAGIC);
  cp_put_u32(h+4,CP_WIRE_READY);cp_put_u32(h+8,len);
  assert(write(fd[0],h,12)==12);
  if(len)assert(write(fd[0],data,len)==(ssize_t)len);
  close(fd[0]);int r=cp_receive_fd(fd[1],check,NULL);close(fd[1]);return r;
}
int main(void) {
  assert(trial(1,1)==0 && calls==1);
  assert(trial(2,1)==-1 && calls==1);
  assert(trial(1,2)==-1 && calls==1);
  assert(trial(1,0)==-1 && calls==1);
  puts("PASS: explicit provider-ready validated, malformed state rejected");
}
