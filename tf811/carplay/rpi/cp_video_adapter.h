#ifndef CP_VIDEO_ADAPTER_H
#define CP_VIDEO_ADAPTER_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
void cp_video_set_enabled(bool value);
void cp_video_receiver_cb(uint32_t type,const uint8_t *p,size_t n,void *ctx);
#endif
