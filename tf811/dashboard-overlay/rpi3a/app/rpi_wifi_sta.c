#define _DEFAULT_SOURCE
/* Linux STA backend for boards where wpa_supplicant owns wlan0 at boot.
 * Uses the existing control socket; does not kill Wi-Fi, SSH or Bluetooth
 * daemons, and never places credentials in shell arguments or log output.
 */
#include "rpi_wifi_sta.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <net/if.h>
#include <pthread.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#define MAX_APS 16
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static bool scanning,applying,refreshing; static time_t last_refresh;
static bool aa_ap_active(void) { return access("/run/tf811-aa-ap.active", F_OK) == 0; }
static rpi_wifi_ap_t aps[MAX_APS];
static int ap_count;
static char ssid_now[65], ip_now[32], state_now[48]="Checking Wi-Fi";
static unsigned counter;
/* Each request uses its own temporary, private datagram socket. */
static bool ctrl(const char *cmd,char *out,size_t cap)
{
 const char *paths[]={"/tmp/wpa_supplicant/wlan0","/var/run/wpa_supplicant/wlan0"};
 struct sockaddr_un local={.sun_family=AF_UNIX},peer={.sun_family=AF_UNIX};
 int fd=socket(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC,0); if(fd<0||cap<2){if(fd>=0)close(fd);return false;}
 unsigned n=__atomic_add_fetch(&counter,1,__ATOMIC_RELAXED);
 snprintf(local.sun_path,sizeof(local.sun_path),"/tmp/tf811-wpa-%ld-%u",(long)getpid(),n);
 if(bind(fd,(struct sockaddr*)&local,sizeof(local))<0){close(fd);return false;}
 chmod(local.sun_path,0600); bool ok=false;
 for(unsigned i=0;i<sizeof(paths)/sizeof(paths[0]);i++) {
  snprintf(peer.sun_path,sizeof(peer.sun_path),"%s",paths[i]);
  if(connect(fd,(struct sockaddr*)&peer,sizeof(peer))==0){ok=true;break;}
 }
 if(ok) {
  ok=false;
  if(send(fd,cmd,strlen(cmd),0)==(ssize_t)strlen(cmd)) {
   struct pollfd p={.fd=fd,.events=POLLIN}; if(poll(&p,1,2000)>0) {
    ssize_t r=recv(fd,out,cap-1,0); if(r>0){out[r]=0;ok=true;}
   }
  }
 }
 close(fd);unlink(local.sun_path); if(!ok)out[0]=0;return ok;
}
static bool field(const char *txt,const char *name,char *out,size_t cap)
{
 size_t n=strlen(name); const char *p=txt; out[0]=0;
 while(*p){const char *e=strchr(p,'\n');if(!e)e=p+strlen(p);if((size_t)(e-p)>n&&p[n]=='='&&!strncmp(p,name,n)){size_t len=(size_t)(e-p)-n-1;if(len>=cap)len=cap-1;memcpy(out,p+n+1,len);out[len]=0;return true;}p=*e?e+1:e;}
 return false;
}
static bool status(char *s,char *ip,char *st,int *id)
{
 char buf[2048],idbuf[16]; if(!ctrl("STATUS",buf,sizeof(buf)))return false;
 field(buf,"ssid",s,65);field(buf,"ip_address",ip,32);field(buf,"wpa_state",st,48);if(id)*id=field(buf,"id",idbuf,sizeof(idbuf))?atoi(idbuf):-1;return true;
}
static void refresh(void)
{
 char s[65],ip[32],st[48];if(status(s,ip,st,NULL)){pthread_mutex_lock(&lock);if(!applying){snprintf(ssid_now,sizeof(ssid_now),"%s",s);snprintf(ip_now,sizeof(ip_now),"%s",ip);snprintf(state_now,sizeof(state_now),"%s",st);}pthread_mutex_unlock(&lock);}
}
static void *refresh_worker(void *arg)
{
 (void)arg;refresh();pthread_mutex_lock(&lock);refreshing=false;pthread_mutex_unlock(&lock);return NULL;
}
static void refresh_async(void)
{
 time_t now=time(NULL);pthread_mutex_lock(&lock);if(refreshing||applying||(last_refresh&&now==last_refresh)){pthread_mutex_unlock(&lock);return;}refreshing=true;last_refresh=now;pthread_mutex_unlock(&lock);
 pthread_t t;if(!pthread_create(&t,NULL,refresh_worker,NULL))pthread_detach(t);else{pthread_mutex_lock(&lock);refreshing=false;pthread_mutex_unlock(&lock);}
}
void rpi_wifi_sta_load(bool *en,char *s,size_t sc,char *p,size_t pc)
{
 refresh_async(); pthread_mutex_lock(&lock);if(en)*en=!aa_ap_active();if(s&&sc)snprintf(s,sc,"%s",ssid_now);if(p&&pc)p[0]=0;pthread_mutex_unlock(&lock); /* no password export */
}
static bool okcmd(const char *cmd){char b[128];return ctrl(cmd,b,sizeof(b))&&!strncmp(b,"OK",2);}
static bool netset(int id,const char *key,const char *value){char cmd[256];if(snprintf(cmd,sizeof(cmd),"SET_NETWORK %d %s %s",id,key,value)>=(int)sizeof(cmd))return false;bool ok=okcmd(cmd);memset(cmd,0,sizeof(cmd));return ok;}
struct req{bool enabled;char ssid[65],pass[65];};
static bool quote_pass(const char *p,char *out,size_t cap)
{
 size_t n=strlen(p);if(n==64){bool hex=true;for(size_t i=0;i<n;i++)if(!isxdigit((unsigned char)p[i]))hex=false;if(hex){snprintf(out,cap,"%s",p);return true;}}
 if(n<8||n>63)return false;size_t j=0;out[j++]='"';for(size_t i=0;i<n;i++){unsigned char c=p[i];if(c<32||c==127||j+3>=cap)return false;if(c=='"'||c=='\\')out[j++]='\\';out[j++]=c;}out[j++]='"';out[j]=0;return true;
}
static void *apply_worker(void *arg)
{
 struct req *r=arg;char s[65]={0},ip[32]={0},st[48]={0},buf[256],cmd[64],hex[65],psk[140];int old=-1,id=-1;bool success=false;
 if(!r->enabled) {
  success=system("/usr/sbin/tf811-aa-network ap")==0;
  goto done;
 }
 if(aa_ap_active() && system("/usr/sbin/tf811-aa-network sta")!=0)goto done;
 if(!r->ssid[0]){success=true;goto done;}
 status(s,ip,st,&old);
 if(!strcmp(s,r->ssid)&&!r->pass[0]&&!strcmp(st,"COMPLETED")){success=true;goto done;}
 size_t n=strlen(r->ssid);if(!n||n>32)goto done;for(size_t i=0;i<n;i++)snprintf(hex+2*i,3,"%02x",(unsigned char)r->ssid[i]);
 if(r->pass[0]&&!quote_pass(r->pass,psk,sizeof(psk)))goto done;
 if(!ctrl("ADD_NETWORK",buf,sizeof(buf))||!isdigit((unsigned char)buf[0]))goto done;id=atoi(buf);
 if(!netset(id,"ssid",hex)||!netset(id,"key_mgmt",r->pass[0]?"WPA-PSK":"NONE"))goto rollback;
 if(r->pass[0]&&!netset(id,"psk",psk))goto rollback;
 snprintf(cmd,sizeof(cmd),"SELECT_NETWORK %d",id);if(!okcmd(cmd))goto rollback;
 for(int i=0;i<30;i++){int current=-1;usleep(500000);if(status(s,ip,st,&current)&&current==id&&!strcmp(st,"COMPLETED")){success=true;break;}}
 if(!success)goto rollback;
 /* Persist only after real association. wpa_supplicant writes its own config
  * with mode 0600; retain the old profile for rollback. */
 if(system("udhcpc -i wlan0 -n -q -t 5 -T 2 >/dev/null 2>&1")!=0){success=false;goto rollback;}
 if(!okcmd("SET update_config 1")||!okcmd("SAVE_CONFIG")){success=false;goto rollback;}
 goto done;
rollback:
 if(id>=0){snprintf(cmd,sizeof(cmd),"REMOVE_NETWORK %d",id);okcmd(cmd);}
 if(old>=0){snprintf(cmd,sizeof(cmd),"SELECT_NETWORK %d",old);okcmd(cmd);}
done:
 memset(psk,0,sizeof(psk));memset(r,0,sizeof(*r));free(r);pthread_mutex_lock(&lock);applying=false;snprintf(state_now,sizeof(state_now),"%s",success?"COMPLETED":"Connection failed; previous profile retained");pthread_mutex_unlock(&lock);refresh();return NULL;
}
void rpi_wifi_sta_apply(bool enabled,const char *ssid,const char *pass)
{
 struct req *r=calloc(1,sizeof(*r));if(!r)return;
 r->enabled=enabled;
 snprintf(r->ssid,sizeof(r->ssid),"%s",ssid?ssid:"");snprintf(r->pass,sizeof(r->pass),"%s",pass?pass:"");
 pthread_mutex_lock(&lock);if(applying){pthread_mutex_unlock(&lock);memset(r,0,sizeof(*r));free(r);return;}applying=true;pthread_mutex_unlock(&lock);
 pthread_t t;if(!pthread_create(&t,NULL,apply_worker,r))pthread_detach(t);else{memset(r,0,sizeof(*r));free(r);pthread_mutex_lock(&lock);applying=false;pthread_mutex_unlock(&lock);}
}
static int cmp(const void *a,const void *b){return ((const rpi_wifi_ap_t*)b)->rssi-((const rpi_wifi_ap_t*)a)->rssi;}
/* Listen for completion instead of assuming a fixed scan duration. */
static void scan_wait_complete(void)
{
 const char *paths[]={"/tmp/wpa_supplicant/wlan0","/var/run/wpa_supplicant/wlan0"};
 struct sockaddr_un local={.sun_family=AF_UNIX},peer={.sun_family=AF_UNIX};
 int fd=socket(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC,0);if(fd<0)return;
 unsigned n=__atomic_add_fetch(&counter,1,__ATOMIC_RELAXED);
 snprintf(local.sun_path,sizeof(local.sun_path),"/tmp/tf811-scan-%ld-%u",(long)getpid(),n);
 if(bind(fd,(struct sockaddr*)&local,sizeof(local))<0){close(fd);return;}
 chmod(local.sun_path,0600);bool connected=false;
 for(unsigned i=0;i<sizeof(paths)/sizeof(paths[0]);i++){snprintf(peer.sun_path,sizeof(peer.sun_path),"%s",paths[i]);if(connect(fd,(struct sockaddr*)&peer,sizeof(peer))==0){connected=true;break;}}
 if(connected){char msg[1024];struct pollfd p={.fd=fd,.events=POLLIN};
  if(send(fd,"ATTACH",6,0)==6&&poll(&p,1,2000)>0){ssize_t r=recv(fd,msg,sizeof(msg)-1,0);if(r>0){msg[r]=0;if(!strncmp(msg,"OK",2)){
    (void)okcmd("SCAN");
    struct timespec begin,now;clock_gettime(CLOCK_MONOTONIC,&begin);
    for(;;){clock_gettime(CLOCK_MONOTONIC,&now);if(now.tv_sec-begin.tv_sec>=18)break;p.revents=0;if(poll(&p,1,500)>0){r=recv(fd,msg,sizeof(msg)-1,0);if(r>0){msg[r]=0;if(strstr(msg,"CTRL-EVENT-SCAN-RESULTS")||strstr(msg,"CTRL-EVENT-SCAN-FAILED"))break;}}}
    (void)send(fd,"DETACH",6,0);
  }}}
 }
 close(fd);unlink(local.sun_path);
}
static void *scan_worker(void *arg)
{
 (void)arg; char *buf=malloc(8192);rpi_wifi_ap_t hits[MAX_APS]={0};int n=0;
 if(buf){scan_wait_complete();if(ctrl("SCAN_RESULTS",buf,8192)){
 char *save,*line=strtok_r(buf,"\n",&save);while((line=strtok_r(NULL,"\n",&save))){char *cols[5]={line};bool valid=true;for(int j=1;j<5;j++){char *tab=strchr(cols[j-1],'\t');if(!tab){valid=false;break;}*tab=0;cols[j]=tab+1;}if(!valid||!cols[4][0])continue;int signal=atoi(cols[2]),dup=-1;for(int j=0;j<n;j++)if(!strcmp(hits[j].ssid,cols[4]))dup=j;if(dup>=0){if(signal>hits[dup].rssi)hits[dup].rssi=signal;}else if(n<MAX_APS){snprintf(hits[n].ssid,sizeof(hits[n].ssid),"%s",cols[4]);hits[n].rssi=signal;hits[n].secured=strstr(cols[3],"WPA")||strstr(cols[3],"WEP");n++;}}
 }free(buf);}qsort(hits,n,sizeof(hits[0]),cmp);pthread_mutex_lock(&lock);memcpy(aps,hits,n*sizeof(hits[0]));ap_count=n;scanning=false;pthread_mutex_unlock(&lock);return NULL;
}
void rpi_wifi_sta_start_scan(void){pthread_mutex_lock(&lock);if(scanning||applying||aa_ap_active()){pthread_mutex_unlock(&lock);return;}scanning=true;pthread_mutex_unlock(&lock);pthread_t t;if(!pthread_create(&t,NULL,scan_worker,NULL))pthread_detach(t);else{pthread_mutex_lock(&lock);scanning=false;pthread_mutex_unlock(&lock);}}
bool rpi_wifi_sta_is_scanning(void){pthread_mutex_lock(&lock);bool r=scanning;pthread_mutex_unlock(&lock);return r;}
int rpi_wifi_sta_get_scan_results(rpi_wifi_ap_t *out,int max){if(!out||max<=0)return 0;pthread_mutex_lock(&lock);int n=ap_count<max?ap_count:max;memcpy(out,aps,n*sizeof(*out));pthread_mutex_unlock(&lock);return n;}
bool rpi_wifi_sta_is_enabled(void){return !aa_ap_active();}
void rpi_wifi_sta_request_aa(void){if(!aa_ap_active())rpi_wifi_sta_apply(false,NULL,NULL);}
bool rpi_wifi_sta_aa_ready(void){pthread_mutex_lock(&lock);bool ready=!applying;pthread_mutex_unlock(&lock);return ready&&aa_ap_active();}
void rpi_wifi_sta_get_status(char *out,size_t cap){if(!out||!cap)return;if(aa_ap_active()){snprintf(out,cap,"AA AP: 192.168.4.1");return;}refresh_async();pthread_mutex_lock(&lock);if(applying)snprintf(out,cap,"Wi-Fi: connecting...");else if(ip_now[0])snprintf(out,cap,"Wi-Fi IP: %s",ip_now);else snprintf(out,cap,"Wi-Fi: %s",state_now);pthread_mutex_unlock(&lock);}
