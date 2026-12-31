#ifndef RPI_AA_IDENTITY_H
#define RPI_AA_IDENTITY_H
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#define AA_WIFI_CONF_PATH "/etc/vesc-display/aa-wifi.conf"
/* Read only identity; never log configuration or its secrets. */
static inline void rpi_aa_identity_at(char *out, size_t cap,
                                     const char *mac_path, const char *config_path)
{
    if (!cap) return;
    snprintf(out,cap,"AAHU-RPI3");
    FILE *f=fopen(mac_path,"r");
    if (f) {
        char mac[32]; unsigned b[6];
        if (fgets(mac,sizeof mac,f) && sscanf(mac,"%x:%x:%x:%x:%x:%x",&b[0],&b[1],&b[2],&b[3],&b[4],&b[5])==6)
            snprintf(out,cap,"AAHU-%02X%02X",b[4]&255,b[5]&255);
        fclose(f);
    }
    f=fopen(config_path,"r");
    if (!f) return;
    char line[160];
    while (fgets(line,sizeof line,f)) {
        line[strcspn(line,"\r\n")]=0;
        if (!strncmp(line,"SSID=",5) && line[5]) snprintf(out,cap,"%s",line+5);
    }
    fclose(f);
}
static inline void rpi_aa_identity(char *out, size_t cap)
{
    rpi_aa_identity_at(out,cap,"/sys/class/net/wlan0/address",AA_WIFI_CONF_PATH);
}
#endif
