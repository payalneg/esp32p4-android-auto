/* Exercise exact provider callbacks with a socketpair; no vendor runtime. */
#define main sdk_entry
#include "tf811_zlink.c"
#undef main
#include <assert.h>
static int events;
static void check(int x,int y,int press){
    assert(x==799 && y==479 && press==1-events);events++;
}
static void expect(int fd,int type,int bytes){
    uint8_t b[32];
    assert(recv(fd,b,12+bytes,MSG_WAITALL)==12+bytes);
    assert(cp_get_u32(b)==CP_WIRE_MAGIC && cp_get_u32(b+4)==(unsigned)type &&
           cp_get_u32(b+8)==(unsigned)bytes);
    if(type==CP_WIRE_READY)assert(b[12]==ready);
    if(type==CP_WIRE_SESSION){
        assert(cp_get_u32(b+12)==(unsigned)session_state);
        assert(cp_get_u32(b+16)==(unsigned)phone_type);
    }
}
static const char vid[]={0,0,0,1,0x65,0x22};
static void video(void){on_video((char *)vid,sizeof vid,NULL,NULL);}
static void mode(void){on_cp(0,0,0,0,0,0,NULL);}
static void quiet(int fd){
    uint8_t b;
    assert(recv(fd,&b,1,MSG_DONTWAIT)<0 && (errno==EAGAIN||errno==EWOULDBLOCK));
}
static void state(int fd,int s,int phone) {
    int was_ready=ready;
    on_state(s,phone,NULL);
    if(was_ready&&!ready)expect(fd,CP_WIRE_READY,1);
    expect(fd,CP_WIRE_SESSION,8);
}
static void starts(int fd,int phone){
    state(fd,3,phone);mode();video();assert(!ready);quiet(fd);
    state(fd,4,phone);
    on_video("wrong",5,NULL,NULL);assert(!ready);quiet(fd);
    video();assert(ready);expect(fd,CP_WIRE_READY,1);expect(fd,CP_WIRE_VIDEO,6);
}
static void touches(int fd,int n){
    uint8_t b[24];cp_put_u32(b,CP_WIRE_MAGIC);cp_put_u32(b+4,5);cp_put_u32(b+8,12);
    cp_put_u32(b+12,799);cp_put_u32(b+16,479);
    for(int i=1;i>=0;i--){cp_put_u32(b+20,i);assert(write(fd,b,24)==24);}
    cp_put_u32(b+12,800);assert(write(fd,b,24)==24);
    assert(input_loop()==2 && events==n);
}
int main(void){
    int f[2];assert(!socketpair(AF_UNIX,SOCK_STREAM,0,f));conn=f[0];touch=check;
    int fd=f[1];
    /* A mode outside a session cannot arm the next one. */
    mode();state(fd,4,5);video();assert(!ready);quiet(fd);
    mode();video();assert(ready);expect(fd,CP_WIRE_READY,1);expect(fd,CP_WIRE_VIDEO,6);
    /* A duplicate STREAMING event preserves a valid same-session mode. */
    state(fd,4,5);assert(ready);
    video();expect(fd,CP_WIRE_VIDEO,6);
    touches(fd,2);
    /* Neither AA nor unknown type can acquire the CP video path. */
    state(fd,6,5);assert(!ready);
    mode();state(fd,3,7);mode();state(fd,4,7);video();assert(!ready);quiet(fd);
    touches(fd,2);
    state(fd,3,99);mode();state(fd,4,99);video();assert(!ready);quiet(fd);
    /* Regressions: mode before state4, session/device change, reconnect. */
    starts(fd,5);
    state(fd,3,5);state(fd,4,5);video();assert(!ready);quiet(fd);
    starts(fd,5);
    state(fd,4,1);video();assert(!ready);quiet(fd);
    starts(fd,1);
    state(fd,6,1);mode();state(fd,4,1);video();assert(!ready);quiet(fd);
    close(f[0]);close(fd);puts("PASS: CP gate, both callback orders, stale mode, AA/unknown, video, touch, bounds, disconnect");
}
