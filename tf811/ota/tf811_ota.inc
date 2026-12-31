/* TF811 only. Signed updates relative to an immutable SquashFS baseline. */
#include "tf811_pub.h"
#include <mbedtls/pk.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <stdatomic.h>
#include <signal.h>
#include <time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <strings.h>
#define DIR811 "/vescfs/.tf811"
#define CUR811 DIR811 "/active"
#define NEW811 DIR811 "/next"
#define TRY811 DIR811 "/trial"
#define TMP811 "/run/tf811-app/vesc-display"
#define OK811 "/run/tf811-app/ok"
#define LIMIT811 524288U
#define MAXELF811 4194304U
#ifndef TF_BUILD
#define TF_BUILD 1
#endif
static atomic_ulong restart_at;
static atomic_int installing;
static bool s_is_overlay;
static const char *base811(void){
 return access("/run/aa-sd/vesc-display",X_OK)==0?"/run/aa-sd/vesc-display":"/usr/bin/vesc-display";
}
static unsigned long now811(void){
 struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);
 unsigned long ms=(unsigned long)t.tv_sec*1000UL+(unsigned long)(t.tv_nsec/1000000L);
 return ms?ms:1UL;
}
static uint32_t le811(const unsigned char *p){uint32_t x;memcpy(&x,p,4);return x;}
static int hash811(const unsigned char *b,size_t n,const unsigned char *want){
 unsigned char h[32];return mbedtls_sha256(b,n,h,0)==0&&!memcmp(h,want,32);
}
static int save811(const char *file,const unsigned char *b,size_t n,mode_t mode){
 int fd=open(file,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,mode);
 if(fd<0)return -1;
 size_t pos=0;
 while(pos<n){ssize_t z=write(fd,b+pos,n-pos);if(z<=0)break;pos+=z;}
 int ok=pos==n && fsync(fd)==0; if(close(fd))ok=0;
 if(!ok)unlink(file);
 return ok?0:-1;
}
static int expand811(const unsigned char *b,size_t n,int materialize){
 if(n<150||n>LIMIT811||memcmp(b,"TF811UP1",8))return 9;
 unsigned seq=le811(b+8),sz=le811(b+12),z=le811(b+16);
 if(sz<64||sz>MAXELF811||z>n-84||n-84-z>80||n-84-z<64||seq<=TF_BUILD)return 2;
 mbedtls_pk_context pk;mbedtls_pk_init(&pk);
 unsigned char h[32];
 int bad=mbedtls_pk_parse_public_key(&pk,ota_pub,sizeof ota_pub)||
   mbedtls_sha256(b,84+z,h,0)||
   mbedtls_pk_verify(&pk,MBEDTLS_MD_SHA256,h,32,b+84+z,n-84-z);
 mbedtls_pk_free(&pk);if(bad)return 4;
 int fd=open(base811(),O_RDONLY);
 struct stat st;
 if(fd<0)return 5;
 if(fstat(fd,&st)||st.st_size<=0||st.st_size>MAXELF811){close(fd);return 5;}
 unsigned char *base=mmap(NULL,st.st_size,PROT_READ,MAP_PRIVATE,fd,0);close(fd);
 if(base==MAP_FAILED)return 3;
 int rc=5;unsigned char *patch=NULL,*out=NULL;
 if(!hash811(base,st.st_size,b+20))goto end;
 rc=3;uLongf plen=sz*2+32;
 patch=malloc(plen);out=malloc(sz);if(!patch||!out)goto end;
 rc=9;if(uncompress(patch,&plen,b+84,z)!=Z_OK)goto end;
 size_t i=0,w=0;
 while(i+4<=plen){
  uint32_t op=le811(patch+i),k=op&0x7fffffff;i+=4;
  if(!k||k>sz-w)goto end;
  if(op>>31){
   if(i+4>plen)goto end;
   unsigned off=le811(patch+i);i+=4;
   if(off>(unsigned)st.st_size||k>(unsigned)st.st_size-off)goto end;
   memcpy(out+w,base+off,k);
  }else{
   if(k>plen-i)goto end;
   memcpy(out+w,patch+i,k);i+=k;
  }w+=k;
 }
 if(i!=plen||w!=sz||memcmp(out,"\177ELF\1\1",6)||out[18]!=40||out[19]||
    !hash811(out,sz,b+52))goto end;
 rc=0;
 if(materialize){unlink(TMP811);if(save811(TMP811,out,sz,0700))rc=6;}
end:
 free(patch);free(out);munmap(base,st.st_size);return rc;
}
static int unpack811(const char *file){
 int fd=open(file,O_RDONLY|O_NOFOLLOW);if(fd<0)return -1;
 struct stat st;int rc=-1;
 if(!fstat(fd,&st)&&S_ISREG(st.st_mode)&&st.st_size>=150&&st.st_size<=LIMIT811){
  unsigned char *b=mmap(NULL,st.st_size,PROT_READ,MAP_PRIVATE,fd,0);
  if(b!=MAP_FAILED){rc=expand811(b,st.st_size,1);munmap(b,st.st_size);}
 }
 close(fd);return rc;
}
static uint32_t pkg_seq811(const char *file){
 int fd=open(file,O_RDONLY|O_NOFOLLOW);if(fd<0)return 0;
 unsigned char h[12];ssize_t r=read(fd,h,sizeof h);close(fd);
 if(r!=(ssize_t)sizeof h||memcmp(h,"TF811UP1",8))return 0;
 return le811(h+8);
}
static void marker811(void){
 if(s_is_overlay){int fd=open(OK811,O_CREAT|O_WRONLY|O_NOFOLLOW,0600);if(fd>=0)close(fd);}
}
void rpi_ota_confirm_boot(void){marker811();}
bool rpi_ota_restart_requested(void){
 unsigned long at=atomic_load(&restart_at);
 return at && (long)(now811()-at)>=0;
}
bool rpi_ota_has_previous(void){return false;}
int rpi_ota_rollback(char *msg,size_t n){set_err(msg,n,"Local recovery only");return 9;}
int tf_start811(void){
 if(getenv("TF811_OVERLAY")){s_is_overlay=true;unsetenv("TF811_OVERLAY");return 0;}
 mkdir("/run/tf811-app",0700);
 if(!access(TRY811,F_OK)){unlink(TRY811);sync();}
 uint32_t cur_seq=pkg_seq811(CUR811);
 const char *files[]={NEW811,CUR811};
 for(int i=0;i<2;i++){
  const char *file=files[i];
  if(access(file,F_OK))continue;
  if(i==0 && cur_seq>0 && pkg_seq811(file)<=cur_seq){
   fprintf(stderr,"OTA downgrade rejected, keeping active\n");unlink(file);continue;
  }
  if(unpack811(file)){fprintf(stderr,"OTA invalid, using fallback\n");unlink(file);continue;}
  if(i==0 && rename(NEW811,TRY811))continue;
  unlink(OK811);
  pid_t child=fork();if(child<0)return 0;
  if(!child){
   setenv("TF811_OVERLAY","1",1);execl(TMP811,"vesc-display",(char*)0);_exit(127);
  }
  prctl(PR_SET_NAME,"tf811-watch",0,0,0);
  int st=0,healthy=0;
  for(int tick=0;tick<300;tick++){
   if(waitpid(child,&st,WNOHANG)==child){child=-1;break;}
   if(access(OK811,F_OK)==0){healthy=1;break;}
   usleep(100000);
  }
  if(!healthy){
   if(child>0){kill(child,SIGKILL);waitpid(child,&st,0);}
   fprintf(stderr,"OTA health timeout/exit; restoring previous image\n");
   /* Never delete an already-confirmed CUR811 on a single stop/timeout. */
   if(i==0){unlink(TRY811);sync();}
   unlink(TMP811);continue;
  }
  if(i==0){if(rename(TRY811,CUR811))perror("OTA commit");sync();}
  fprintf(stderr,"OTA confirmed\n");
  _exit(0);
 }
 prctl(PR_SET_NAME,"vesc-display",0,0,0);unlink(TMP811);return 0;
}
void tf_restart811(void){
 unsetenv("TF811_OVERLAY");
 execl(base811(),"vesc-display",(char*)0);
 perror("OTA restart");
}
int rpi_ota_install_buffer(const uint8_t *b,size_t n,const uint8_t *sha,char *msg,size_t cap){
 int rc=9;
 if(!b||n<150||n>LIMIT811){set_err(msg,cap,"Bad package size");return 2;}
 if(atomic_exchange(&installing,1)){set_err(msg,cap,"Update in progress");return 5;}
 if(!access("/run/nor-busy",F_OK)||!access(TRY811,F_OK)){rc=5;goto done;}
 if(sha&&!hash811(b,n,sha)){rc=4;goto done;}
 rc=expand811(b,n,0);if(rc)goto done;
 rc=6;
 if(mkdir(DIR811,0700)&&errno!=EEXIST)goto done;
 struct statvfs v;if(statvfs(DIR811,&v)||(uint64_t)v.f_bavail*v.f_frsize<n+98304)goto done;
 unlink(DIR811 "/part");
 if(save811(DIR811 "/part",b,n,0600)||rename(DIR811 "/part",NEW811))goto done;
 unsigned long at=now811()+1500UL;
 sync();rc=0;atomic_store(&restart_at,at?at:1UL);
done:
 if(rc){atomic_store(&installing,0);set_err(msg,cap,rc==4?"Invalid signature or SHA":rc==6?"Storage full or read-only":rc==2?"Wrong version or size":"Wrong base, busy or invalid package");}
 return rc;
}
#include <arpa/inet.h>
#include <sys/time.h>
static void reply811(int f,int status,const char *type,const char *body){
 char h[320];int n=snprintf(h,sizeof h,"HTTP/1.1 %d %s\r\nContent-Type: %s\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: %zu\r\n\r\n",status,status==200?"OK":"Error",type,strlen(body));
 send(f,h,n,MSG_NOSIGNAL);send(f,body,strlen(body),MSG_NOSIGNAL);
}
static void serve811(int fd){
 unsigned long start=now811();
 char b[4097]={0};size_t n=0;char *sep=NULL;
 while(n<4096){
  if((unsigned long)(now811()-start)>15000UL)return;
  ssize_t k=recv(fd,b+n,4096-n,0);if(k<=0)return;n+=k;
  if((sep=strstr(b,"\r\n\r\n")))break;
 }
 if(!sep)return;
 *sep=0;
 if(!strncmp(b,"GET /info ",10)){
  char json[240];snprintf(json,sizeof json,"{\"board\":\"tf811\",\"platform\":\"linux-armv7\",\"version\":\"%s\",\"build\":%d,\"overlay\":%s,\"storage\":\"%s\"}\n",RPI_APP_VERSION,TF_BUILD,s_is_overlay?"true":"false",access("/run/aa-sd/vesc-display",X_OK)?"NOR":"SD");
  reply811(fd,200,"application/json",json);return;
 }
 if(!strncmp(b,"GET /ota ",9)||!strncmp(b,"GET / ",6)){
  char page[2300];
  snprintf(page,sizeof page,"<!doctype html><meta name=viewport content='width=device-width, initial-scale=1'><title>TF811</title><style>body{background:#0b1520;color:white;font:18px system-ui;margin:10vh auto;max-width:28em;padding:20px}button,input{padding:14px 0;width:100%%}button{background:#28c7cb;border:none;border-radius:10px;font-weight:bold}p{color:#c1d5e0}</style><small>SUPER VESC / TF811 / %s</small><h2>Dashboard update</h2>%s-%d<p>Select a signed .tf811 package. Keep power connected. Settings are preserved.</p><input type=file id=file accept=.tf811><button id=go>Install update</button><p id=result></p><script>go.onclick=async()=>{let f=file.files[0];if(!f)return;go.disabled=true;result.textContent='Uploading...';try{let r=await fetch('/ota',{method:'POST',body:f});result.textContent=await r.text();if(r.ok)setTimeout(()=>location.reload(),15000)}catch(e){result.textContent='Check display and reload.'}go.disabled=false}</script>",access("/run/aa-sd/vesc-display",X_OK)?"NOR":"SD",RPI_APP_VERSION,TF_BUILD);
  reply811(fd,200,"text/html",page);return;
 }
 if(strncmp(b,"POST /ota ",10)){reply811(fd,404,"text/plain","Not found");return;}
 size_t len=0;char *save=NULL;
 for(char *l=strtok_r(b,"\r\n",&save);l;l=strtok_r(NULL,"\r\n",&save)){
  if(!strncasecmp(l,"Transfer-Encoding:",18))return;
  if(!strncasecmp(l,"Content-Length:",15)){
   if(len)return;
   const char *p=l+15;while(*p==' '||*p=='\t')p++;
   if(*p<'0'||*p>'9'){reply811(fd,400,"text/plain","Bad size");return;}
   char *end=NULL;unsigned long z=strtoul(p,&end,10);
   while(end&&(*end==' '||*end=='\t'))end++;
   if(!end||*end||z<150||z>LIMIT811){reply811(fd,400,"text/plain","Bad size");return;}len=z;
  }
 }
 size_t have=n-(size_t)(sep+4-b);
 if(!len||have>len)return;
 unsigned char *buf=malloc(len);if(!buf)return;
 memcpy(buf,sep+4,have);
 while(have<len){
  if((unsigned long)(now811()-start)>15000UL){free(buf);return;}
  ssize_t k=recv(fd,buf+have,len-have,0);if(k<=0){free(buf);return;}have+=k;
 }
 char err[120]={0};
 int rc=rpi_ota_install_buffer(buf,len,NULL,err,sizeof err);
 free(buf);
 reply811(fd,rc?400:200,"text/plain",rc?err:"Signed package accepted. Restarting; check build after startup.");
}
static void *http811(void *unused){
 (void)unused;
 int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0),one=1;if(fd<0)return NULL;
 setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof one);
 struct sockaddr_in a={.sin_family=AF_INET,.sin_port=htons(80),.sin_addr.s_addr=htonl(INADDR_ANY)};
 if(bind(fd,(void*)&a,sizeof a)||listen(fd,3)){perror("TF811 HTTP");close(fd);return NULL;}
 fprintf(stderr,"TF811 signed OTA HTTP+BLE build=%d\n",TF_BUILD);
 for(;;){
  int c=accept4(fd,NULL,NULL,SOCK_CLOEXEC);if(c<0){if(errno==EINTR)continue;break;}
  struct timeval tv={.tv_sec=8};setsockopt(c,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof tv);setsockopt(c,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof tv);
  serve811(c);close(c);
 }
 close(fd);return NULL;
}
void http_start811(void){pthread_t t;if(!pthread_create(&t,NULL,http811,NULL))pthread_detach(t);}
