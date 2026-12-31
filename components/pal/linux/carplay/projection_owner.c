#include "projection_owner.h"
#include <stdatomic.h>
static atomic_int current=PROJECTION_NONE;
bool projection_try_acquire(projection_owner_t owner) {
    if (owner!=PROJECTION_ANDROID_AUTO && owner!=PROJECTION_CARPLAY) return false;
    int expected=PROJECTION_NONE;
    return atomic_compare_exchange_strong(&current,&expected,owner);
}
bool projection_release(projection_owner_t owner) {
    if(owner==PROJECTION_NONE)return false;
    int expected=owner;
    return atomic_compare_exchange_strong(&current,&expected,PROJECTION_NONE);
}
projection_owner_t projection_current(void){return (projection_owner_t)atomic_load(&current);}
