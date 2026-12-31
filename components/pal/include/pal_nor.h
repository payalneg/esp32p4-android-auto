#pragma once
#include <stdbool.h>
#if defined(TF811_PORT)
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/wait.h>

static bool pal_nor_from_sd(void) {
    char buf[512]; FILE *f=fopen("/proc/self/mountinfo","r");
    if(!f) return false;
    bool ok=false;
    while(fgets(buf,sizeof buf,f)) {
        if(strstr(buf," 179:2 / / ") && strstr(buf," - ext4 ")) {ok=true;break;}
    }
    fclose(f);
    if(!ok) return false;
    f=fopen("/proc/device-tree/model","r");
    if(!f) return false;
    size_t n=fread(buf,1,sizeof buf-1,f); fclose(f); buf[n]=0;
    return !strcmp(buf,"Podofo TF811-MAIN-V1.0 (V837S)");
}
static pthread_mutex_t nor_mu=PTHREAD_MUTEX_INITIALIZER;
static int nor_state;
static void *nor_task(void *unused) {
    (void)unused;
    int rc=system("/usr/libexec/tf811-install --confirmed >/run/tf811-flash.log 2>&1");
    pthread_mutex_lock(&nor_mu);
    nor_state=(rc==0 ? 2 : -1);
    pthread_mutex_unlock(&nor_mu);
    return NULL;
}
static bool pal_nor_begin(void) {
    if(!pal_nor_from_sd() || access("/usr/libexec/tf811-install",X_OK)) return false;
    pthread_mutex_lock(&nor_mu);
    if(nor_state==1 || nor_state==2) {pthread_mutex_unlock(&nor_mu);return false;}
    nor_state=1;
    unlink("/run/tf811-status");
    pthread_t tid;
    int rc=pthread_create(&tid,NULL,nor_task,NULL);
    if(rc) nor_state=-1; else pthread_detach(tid);
    pthread_mutex_unlock(&nor_mu);
    return rc==0;
}
static int pal_nor_poll(char *text,size_t len) {
    pthread_mutex_lock(&nor_mu);
    int state=nor_state;
    pthread_mutex_unlock(&nor_mu);
    FILE *f=fopen("/run/tf811-status","r");
    if(!f || !fgets(text,len,f)) snprintf(text,len,"%s",state<0?"Install failed. Check log.":"Checking image...");
    if(f) fclose(f);
    text[strcspn(text,"\r\n")]=0;
    return state;
}
#endif
