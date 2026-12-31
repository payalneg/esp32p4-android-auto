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
static int fb=-1;
static void progress(int cur){
 if(fb<0)return;
 unsigned line[480];
 for(int y=0;y<854;y++){
  for(int x=0;x<480;x++)line[x]=(x>=218&&x<262&&y>=60&&y<794)?(y-60<734*cur/245?0xff19c6b8:0xff354254):0xff101928;
  if(pwrite(fb,line,sizeof line,y*sizeof line)!=sizeof line){close(fb);fb=-1;return;}
 }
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
 int s=open("/tmp/nor31.img",O_RDONLY);C(s>=0&&lseek(s,0,SEEK_END)==245*B);
 for(int i=0;i<7;i++){
  char p[64];snprintf(p,sizeof p,"%d",off[i]*B);C(attr(i,"offset",p)&&attr(i,"name",names[i]));
  if(i==0||i==6){C(attr(i,"flags","0x800"));continue;}
  snprintf(p,sizeof p,"/dev/mtd%d",i);fd[i]=open(p,write_mode?O_RDWR|O_SYNC:O_RDONLY);C(fd[i]>=0);
  struct mtd_info_user m;C(!ioctl(fd[i],MEMGETINFO,&m)&&m.erasesize==B&&m.type==MTD_NORFLASH&&m.size==(off[i+1]-off[i])*B&&(m.flags&MTD_WRITEABLE));
 }
 int count=0,changes=0;
 if(write_mode)fb=open("/dev/fb0",O_WRONLY);
 for(int i=1;i<=5;i++){
  for(int j=off[i];j<off[i+1];j++){
   int pos=(j-off[i])*B;
   C(pread(s,in,B,(j-6)*B)==B&&pread(fd[i],old,B,pos)==B);
   if(memcmp(old,in,B)){
    changes++;
    if(write_mode){
     struct erase_info_user e={.start=pos,.length=B};
     C(!ioctl(fd[i],MEMERASE,&e));
     if(i!=4)C(pwrite(fd[i],in,B,pos)==B);
     C(pread(fd[i],old,B,pos)==B&&!memcmp(old,in,B));
    }
   }
   count++;if(!(count%5)||count==245){progress(count);printf("%d/245 verified or compared\n",count);fflush(stdout);}
  }
 }
 printf("done changes=%d write=%d\n",changes,write_mode);return 0;
}