/* Stock TF811 4.9 only. BLKPG_ADD_PARTITION creates RAM kernel mappings,
   never a partition table on disk. Check the original GPT entries first. */
#include <linux/blkpg.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <stdint.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
int main(void){
 static const int off[]={0x60000,0x280000,0xf40000,0xf90000,0xfb0000,0xfd0000,0xfe0000,0x1000000};
 static const char *names[]={"boot","rootfs","rootfs_data","env","bootlogo","private","UDISK"};
 int f=open("/dev/mtd0",O_RDONLY);unsigned char g[1536];
 if(f<0||access("/dev/mtd1",F_OK)==0||pread(f,g,sizeof g,0x5c200)!=sizeof g||memcmp(g,"EFI PART",8))return 2;
 for(int i=0;i<7;i++){
  uint64_t a,b;unsigned char *p=g+512+128*i;
  memcpy(&a,p+32,8);memcpy(&b,p+40,8);
  if(a!=(off[i]-0x5c000)/512||b!=(off[i+1]-0x5c000)/512-1)return 3;
  for(unsigned j=0;j<=strlen(names[i]);j++)if(p[56+2*j]!=names[i][j]||p[57+2*j])return 4;
 }
 for(int i=0;i<7;i++){
  struct blkpg_partition part={.start=off[i],.length=off[i+1]-off[i],.pno=i+1};
  strcpy(part.devname,names[i]);strcpy(part.volname,names[i]);
  struct blkpg_ioctl_arg req={.op=BLKPG_ADD_PARTITION,.datalen=sizeof part,.data=&part};
  if(ioctl(f,BLKPG,&req)<0){perror("BLKPG");return 5;}
 }
 close(f);return 0;
}