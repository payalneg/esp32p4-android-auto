/* One outstanding selective telemetry read; all times use wrapping monotonic ms. */
#ifndef RPI_BLE_POLL_H
#define RPI_BLE_POLL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define VESC_POLL_MASK 0x001D7FFFu
#define VESC_POLL_TIMEOUT_MS 500u
#define VESC_POLL_WRITE_RETRY_MS 50u
/* No normal delay; a completed CRC-valid matching frame gates the next read. */
typedef struct {
    bool pending, write_retry;
    uint32_t sent_ms, mask, completed, timeouts, write_failures;
    uint64_t rtt_total_ms;
    uint32_t rtt_max_ms;
} vesc_poll_t;
static inline bool vesc_poll_ready(vesc_poll_t *p, uint32_t now)
{
    if (p->pending) {
        if ((uint32_t)(now - p->sent_ms) < VESC_POLL_TIMEOUT_MS) return false;
        p->pending=false; p->timeouts++;
    }
    if (p->write_retry && (uint32_t)(now - p->sent_ms) < VESC_POLL_WRITE_RETRY_MS) return false;
    p->write_retry=false;
    return true;
}
static inline void vesc_poll_start(vesc_poll_t *p, uint32_t now, uint32_t mask)
{
    p->pending=true; p->write_retry=false; p->sent_ms=now; p->mask=mask;
}
static inline void vesc_poll_send_failed(vesc_poll_t *p, uint32_t now)
{
    if (p->pending) { p->pending=false; p->write_retry=true; p->sent_ms=now; p->write_failures++; }
}
static inline bool vesc_poll_reply(vesc_poll_t *p, const uint8_t *d, size_t n, uint32_t now)
{
    if (!p->pending || !d || n<5 || d[0]!=51) return false;
    uint32_t mask=(uint32_t)d[1]<<24 | (uint32_t)d[2]<<16 | (uint32_t)d[3]<<8 | d[4];
    if (mask!=p->mask || (mask==VESC_POLL_MASK && n<65)) return false;
    uint32_t rtt=now-p->sent_ms;
    p->pending=false; p->completed++; p->rtt_total_ms+=rtt;
    if (rtt>p->rtt_max_ms) p->rtt_max_ms=rtt;
    return true;
}
#endif