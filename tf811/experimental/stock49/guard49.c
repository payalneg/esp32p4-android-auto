/* Test boot only: never launch vendor processes until flash is read-only. */
#define _GNU_SOURCE
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <linux/fs.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <dirent.h>
static int protect(const char *p){
 int fd=open(p,O_RDONLY|O_CLOEXEC),val=1,ro=0;
 if(fd<0 || ioctl(fd,BLKROSET,&val)<0 || ioctl(fd,BLKROGET,&ro)<0 || !ro){
  perror(p);return -1;
 }
 close(fd);return 0;
}
int main(void){
 char b[200];int data=0,priv=0;
 FILE *f=fopen("/proc/mtd","r");
 if(!f)return 1;
 while(fgets(b,sizeof b,f)){
  unsigned n,bytes,erase;char name[64];
  if(sscanf(b,"mtd%u: %x %x \"%63[^\"]",&n,&bytes,&erase,name)!=4)continue;
  if(n==3 && bytes==0x50000 && !strcmp(name,"rootfs_data"))data=1;
  if(n==6 && bytes==0x10000 && !strcmp(name,"private"))priv=1;
 }
 fclose(f);
 if(!data||!priv){puts("TF49: layout mismatch");return 2;}
 DIR *dir=opendir("/dev"); if(!dir)return 3;
 struct dirent *e;
 while((e=readdir(dir))){
  const char *n=e->d_name;
  if(strncmp(n,"mtd",3) && strncmp(n,"mmcblk",6))continue;
  if(strlen(n)>60)return 4;
  strcpy(b,"/dev/");strcat(b,n);
  if(!strncmp(n,"mtdblock",8)||!strncmp(n,"mmcblk",6)){if(protect(b))return 6;}
  else if(n[3]>='0' && n[3]<='9' && mount("/dev/null",b,NULL,MS_BIND,NULL)){perror(b);return 7;}
 }
 closedir(dir);
 if(protect("/dev/mtdblock6")||protect("/dev/mtdblock3")||protect("/dev/mmcblk0"))return 8;
 puts("TF49: storage locked");
 return 0;
}
