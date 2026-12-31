#ifndef RPI_CARPLAY_RECEIVER_H
#define RPI_CARPLAY_RECEIVER_H
#include <stdint.h>
#include <stddef.h>
/* Callback data valid only during the call. A decoder which queues data must copy it. */
typedef void (*cp_receive_cb)(uint32_t type,const uint8_t *data,size_t size,void *ctx);
int cp_connect_local(const char *path);
int cp_receive_fd(int fd,cp_receive_cb cb,void *ctx);
#endif
