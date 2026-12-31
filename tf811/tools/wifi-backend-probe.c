#include "rpi_wifi_sta.h"
#include <stdio.h>
#include <unistd.h>
int main(void){
 char status[128],ssid[65];bool enabled=false;
 rpi_wifi_sta_load(&enabled,ssid,sizeof(ssid),NULL,0);sleep(1);
 rpi_wifi_sta_get_status(status,sizeof(status));printf("status=%s\n",status);
 rpi_wifi_sta_start_scan();for(int i=0;i<10&&rpi_wifi_sta_is_scanning();i++)sleep(1);
 rpi_wifi_ap_t aps[16];int n=rpi_wifi_sta_get_scan_results(aps,16);printf("scan_count=%d\n",n);
 if(n<1)return 1;return 0;
}
