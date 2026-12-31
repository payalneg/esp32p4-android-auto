#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint32_t src[480][800], dst[854][480];
int main(int argc,char **argv){
 if(fread(src,1,sizeof(src),stdin)!=sizeof(src)||getc(stdin)!=EOF)return 2;
 int flip=argc>1 && strcmp(argv[1],"flip")==0;
 unsigned count=0;
 for(unsigned y=0;y<480;y++)for(unsigned x=0;x<800;x++){
  uint32_t c=src[y][x]&0xffffff;
  if(c) count++;
  dst[27+(flip?799-x:x)][flip?y:479-y]=c;
 }
 if(!count)return 3;
 fprintf(stderr,"%u nonblack pixels\n",count);
 return fwrite(dst,1,sizeof(dst),stdout)!=sizeof(dst);
}