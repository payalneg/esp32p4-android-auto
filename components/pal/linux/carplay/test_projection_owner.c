#include "projection_owner.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdatomic.h>
static atomic_int won;
static void *claim(void *arg){
    projection_owner_t owner=*(projection_owner_t*)arg;
    if(projection_try_acquire(owner))atomic_fetch_add(&won,1);
    return 0;
}
int main(void){
    assert(projection_current()==PROJECTION_NONE);
    assert(!projection_try_acquire(PROJECTION_NONE));
    assert(projection_try_acquire(PROJECTION_ANDROID_AUTO));
    assert(!projection_try_acquire(PROJECTION_CARPLAY));
    assert(!projection_release(PROJECTION_CARPLAY));
    assert(projection_current()==PROJECTION_ANDROID_AUTO);
    assert(projection_release(PROJECTION_ANDROID_AUTO));
    assert(projection_try_acquire(PROJECTION_CARPLAY));
    assert(!projection_try_acquire(PROJECTION_ANDROID_AUTO));
    assert(projection_release(PROJECTION_CARPLAY));
    for(int i=0;i<100;i++){
        pthread_t a,b; projection_owner_t aa=PROJECTION_ANDROID_AUTO,cp=PROJECTION_CARPLAY;
        atomic_store(&won,0);
        assert(!pthread_create(&a,0,claim,&aa)); assert(!pthread_create(&b,0,claim,&cp));
        pthread_join(a,0);pthread_join(b,0);
        assert(atomic_load(&won)==1);
        assert(projection_release(projection_current()));
    }
    puts("PASS: exclusive projection acquisition and correct release");
}
