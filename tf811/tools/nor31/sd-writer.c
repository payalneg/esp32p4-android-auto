#define _FILE_OFFSET_BITS 64
#define _GNU_SOURCE
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <mtd/mtd-user.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#define C(x) do{if(!(x)){perror(#x);fprintf(stderr,"FAIL line %d\n",__LINE__);return 1;}}while(0)
enum { B=65536 };
static unsigned char in[B],old[B];
static void progress(int cur){
 FILE *f=fopen("/run/tf811-status.tmp","w");
 if(!f)return;
 fprintf(f,"Writing and verifying NOR: %d%%",cur*100/227);
 if(!fclose(f))rename("/run/tf811-status.tmp","/run/tf811-status");
}
static int attr(int i,const char *field,const char *expected){
 char path[96],v[64];snprintf(path,sizeof path,"/sys/class/mtd/mtd%d/%s",i,field);
 FILE *f=fopen(path,"r");if(!f)return 0;int ok=fscanf(f,"%63s",v)==1&&!strcmp(v,expected);fclose(f);return ok;
}
int main(int argc,char **argv){
 C(argc==2);int write_mode=!strcmp(argv[1],"--install");
 C(write_mode||!strcmp(argv[1],"--check"));
 C(!system("grep -q 'root=/dev/mmcblk0p2 ' /proc/cmdline && ! grep -q mtd /proc/mounts"));
 const char *names[]={"bootloader","dtb","kernel","rootfs","persist","tf811-env","factory-tail"};
 int off[]={0,6,7,78,231,249,251,256},fd[7];
 int s=open("/dev/mmcblk0",O_RDONLY);C(s>=0&&lseek(s,0,SEEK_END)==(off_t)7791968256LL);
 for(int i=0;i<7;i++){
  char p[64];snprintf(p,sizeof p,"%d",off[i]*B);C(attr(i,"offset",p)&&attr(i,"name",names[i]));
  if(i==4)continue;
  if(i==0||i==6){C(attr(i,"flags","0x800"));continue;}
  snprintf(p,sizeof p,"/dev/mtd%d",i);fd[i]=open(p,write_mode?O_RDWR|O_SYNC:O_RDONLY);C(fd[i]>=0);
  struct mtd_info_user m;C(!ioctl(fd[i],MEMGETINFO,&m)&&m.erasesize==B&&m.type==MTD_NORFLASH&&m.size==(off[i+1]-off[i])*B&&(m.flags&MTD_WRITEABLE));
 }
 int count=0,changes=0;

 const int order[]={3,2,1,5};
 for(int k=0;k<4;k++){
  int i=order[k];
  for(int j=off[i];j<off[i+1];j++){
   int pos=(j-off[i])*B;
   C(pread(s,in,B,(2048+j-6)*B)==B&&pread(fd[i],old,B,pos)==B);
   if(memcmp(old,in,B)){
    changes++;
    if(write_mode){
     struct erase_info_user e={.start=pos,.length=B};
     C(!ioctl(fd[i],MEMERASE,&e));
     C(pwrite(fd[i],in,B,pos)==B);
     C(pread(fd[i],old,B,pos)==B&&!memcmp(old,in,B));
    }
   }
   count++;if(!(count%5)||count==227){if(write_mode)progress(count);printf("%d/227 verified or compared\n",count);fflush(stdout);}
  }
 }
 printf("done changes=%d write=%d\n",changes,write_mode);return 0;
}
