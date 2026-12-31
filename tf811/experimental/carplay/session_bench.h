/* ARM32 TF811 only. Isolated bench, no radio, no provisioning.
 * Layout from the stock 108-byte zero-init and libzlink.so d19519c3
 * field loads. Original board profile only; no device identifiers or account data. */
#include <stddef.h>
struct tf_session {
    uint32_t width,height,fps,density;
    uint8_t right_hand,night,pad[2];
    uint32_t modes[4];
    const char *icon_path,*icon_label,*show_name;
    uint8_t phone_audio,pad2[3];
    const char *platform,*vendor,*bt_addr;
    uint8_t force_host,pad3[3];
    const char *aoa_url;
    int32_t mfi_bus,otg_bus;
    const char *host_switch,*device_switch,*log_path;
    uint32_t control_airplay,reserved;
    const void *optional[2];
};
_Static_assert(sizeof(struct tf_session)==108 && offsetof(struct tf_session,phone_audio)==48 &&
               offsetof(struct tf_session,control_airplay)==92,"TF811 ABI mismatch");
static int begin_bench_session(void *lib)
{
    static const struct tf_session cfg={
        .width=854,.height=480,.fps=30,.density=140,.modes={2,16,64,2048},
        .platform="T5",.vendor="sjdc", /* stock TF811 log, same board */
        .phone_audio=1,.mfi_bus=-1,.otg_bus=-1
    };
    int (*begin)(const struct tf_session *)=(void*)cp_dlsym(lib,"libzlink_init_session_2");
    if (!begin) return -1;
    int rc=begin(&cfg);
#ifdef TF49_LOCAL_AP
    /* libzlink_wifi_info: same order as the OEM 4.9 caller. No credentials in logs. */
    int (*info)(const char*,const char*,const char*,int)=(void*)cp_dlsym(lib,"libzlink_wifi_info");
    char key[49]={0};
    FILE *f=fopen("/tmp/tf49.key","r");
    if(!f || !info || fread(key,1,48,f)!=48)return -2;
    fclose(f);
    if(!rc){
        usleep(100000);
        fprintf(stderr,"TF49 wifi rc=%d\n",info("AAHU-6D51",key,"192.168.10.1",36));
    }
    memset(key,0,sizeof key);
#endif
    return rc;
}
