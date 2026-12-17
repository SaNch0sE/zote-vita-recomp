/* gxq.h - Vita render thread: the game thread queues every gxv / gxv3d draw as a closure (function +
 * payload copied into a ring); one consumer thread on core 1 runs them in order. All direct gxv / gxv3d calls made
 * outside the queue (texture create / update / destroy, gxv3d_layout, gxv3d_frame_alloc, frame end / begin) take
 * gxq_lock() so they never run while the consumer is inside GXM. The frame end is a sync point: gxq_sync() waits
 * until the consumer has run everything queued, so epochs and the per-frame ring keep the single-thread meaning.
 * Off (--gxq 0, or the thread failed to start): gxq_on() is 0 and callers run their draws directly. */
#ifndef GXQ_H
#define GXQ_H
#include <stdint.h>

typedef void (*GxqFn)(void *payload);

int gxq_start(void);                        /* create the consumer thread; 0 ok, < 0 failed (stays off) */
void gxq_stop(void);                        /* sync, then stop the thread */
int gxq_on(void);
void *gxq_alloc(GxqFn fn, uint32_t bytes);  /* payload space in the ring (8-aligned); blocks while the ring is full */
void gxq_commit(void);                      /* publish the entry gxq_alloc returned */
void gxq_commit_size(uint32_t bytes);       /* 064: the same with a smaller payload (<= what was reserved) */
void gxq_set_pre_alloc(void (*f)(void));    /* 064: called before every gxq_alloc / gxq_sync (an open batch) */
void gxq_sync(void);                        /* wait until every committed entry has run */
void gxq_lock(void);
void gxq_unlock(void);
const char *gxq_stats_line(double frames);  /* consumer busy / producer wait per frame since the last call */

extern int vita_gxq;                        /* hle_vita.c --gxq 0|1 */
#endif
