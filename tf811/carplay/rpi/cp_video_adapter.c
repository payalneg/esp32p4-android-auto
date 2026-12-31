/* Adapter for the existing RPi Super VESC Display H.264 queue. */
#include "cp_receiver.h"
#include "cp_wire.h"
#include "h264_pipe.h"
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
static atomic_bool enabled = false;
static bool annexb(const uint8_t *p,size_t n){return n>=4&&p[0]==0&&p[1]==0&&(p[2]==1||(p[2]==0&&p[3]==1));}
/* Call only after switching the app to CarPlay mode and initializing H.264. */
void cp_video_set_enabled(bool value){atomic_store(&enabled,value);}
void cp_video_receiver_cb(uint32_t type,const uint8_t *p,size_t n,void *ctx){(void)ctx;
 if(type==CP_WIRE_SESSION&&n==8){fprintf(stderr,"CarPlay session=%u phone=%u\n",cp_get_u32(p),cp_get_u32(p+4));return;}
 if(type!=CP_WIRE_VIDEO || !atomic_load(&enabled) || !p || !annexb(p,n))return;
 /* Existing h264_pipe_push copies input; it is safe for the receiver to free it. */
 h264_pipe_push(p,n,NULL,NULL);
}
