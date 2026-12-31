#ifndef RPI_CARPLAY_WIRE_H
#define RPI_CARPLAY_WIRE_H
#include <stdint.h>
#include <stddef.h>
#define CP_WIRE_MAGIC 0x31305043u /* bytes CP01 */
#define CP_WIRE_MAX (2u*1024u*1024u)
#define CP_WIRE_SESSION 1u
#define CP_WIRE_VIDEO   2u
#define CP_WIRE_STATUS  3u
/* Provider explicitly reports authenticated projection session ready/not ready. */
#define CP_WIRE_READY   4u
#define CP_WIRE_TOUCH   5u /* reverse only: x,y,pressed as LE32, logical 800x480 */
static inline void cp_put_u32(uint8_t *p,uint32_t v){p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);p[2]=(uint8_t)(v>>16);p[3]=(uint8_t)(v>>24);}
static inline uint32_t cp_get_u32(const uint8_t *p){return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);}
#endif
