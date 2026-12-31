#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
int main(void){
    if(access("/dev/mtd0",F_OK)==0 || access("/bin/check49",X_OK))return 1;
    umask(077);
    unsigned char seed[24]; char password[49];
    int fd=open("/dev/urandom",O_RDONLY);
    if(fd<0||read(fd,seed,sizeof seed)!=sizeof seed)return 2;
    close(fd);
    for(int i=0;i<24;i++)snprintf(password+i*2,3,"%02x",seed[i]);
    FILE *k=fopen("/tmp/tf49.key","wx");
    if(!k)return 3;
    fputs(password,k);if(fclose(k))return 4;
    FILE *f=fopen("/tmp/ap49.conf","wx");
    if(!f)return 5;
    fprintf(f,"interface=wlan0\ndriver=nl80211\nssid=AAHU-6D51\ncountry_code=PL\nhw_mode=a\nchannel=36\nmax_num_sta=1\nwmm_enabled=1\nieee80211n=1\nauth_algs=1\nwpa=2\nwpa_key_mgmt=WPA-PSK\nrsn_pairwise=CCMP\nwpa_passphrase=%s\n",password);
    return fclose(f)!=0;
}
