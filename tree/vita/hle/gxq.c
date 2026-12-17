/* gxq.c - Vita render thread: see gxq.h. Single producer (the game thread), single consumer. */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include "gxq.h"
#include "vita_sampler.h"                             /* wait mark for the sampler */

int vita_gxq = 1;

#define RING_BYTES (4u << 20)
typedef struct { uint32_t size; uint32_t pad; GxqFn fn; } Hdr;     /* size = whole entry, 8-aligned; size 0 = wrap */

static uint8_t *ring;
static volatile uint32_t head, tail;        /* byte offsets: producer writes head, consumer writes tail */
static uint32_t pending;                    /* producer: entry being filled (offset), its size */
static uint32_t pending_size;
static volatile int running, started;
static SceUID th = -1, ev = -1;
static SceKernelLwMutexWork mx;
static int mx_ok;
static volatile uint64_t busy_us, wait_us, n_cmd, n_full;
/* lazy wake-up - gxq_commit signals the event flag only when the consumer is (about to be) asleep
   (c_idle), not on every command (400-500 sceKernelSetEventFlag system calls per frame on the game thread).
   Consumer: c_idle = 1, full barrier, re-check the ring, then wait; producer: head = ..., full barrier, signal if
   c_idle - so a command published while the consumer goes to sleep is always seen or signalled. HLE_GXQ_LAZYSIG=0:
   signal every commit (the old behaviour). */
static volatile int c_idle;
static int lazysig = -1;
static volatile uint64_t n_sig;
static uint64_t b0, w0, c0, f0, s0;

static uint64_t now_us(void) { return sceKernelGetProcessTimeWide(); }

void gxq_lock(void) { if (mx_ok) sceKernelLockLwMutex(&mx, 1, NULL); }
void gxq_unlock(void) { if (mx_ok) sceKernelUnlockLwMutex(&mx, 1); }
int gxq_on(void) { return started && running; }

static int consumer(SceSize argc, void *argp)
{
    (void)argc; (void)argp;
    vita_cpu_track("gxq");
    while (running) {
        if (tail == head) {
            unsigned int out;
            c_idle = 1;
            __sync_synchronize();
            if (tail == head) sceKernelWaitEventFlag(ev, 1, SCE_EVENT_WAITOR | SCE_EVENT_WAITCLEAR, &out, NULL);
            c_idle = 0;
            continue;
        }
        __sync_synchronize();
        Hdr *h = (Hdr *)(ring + tail);
        if (h->size == 0) { tail = 0; continue; }             /* wrap marker */
        uint64_t t0 = now_us();
        gxq_lock();
        h->fn(h + 1);
        gxq_unlock();
        busy_us += now_us() - t0;
        n_cmd++;
        __sync_synchronize();
        tail = (tail + h->size) % RING_BYTES;
    }
    return 0;
}

int gxq_start(void)
{
    if (started || !vita_gxq) return started ? 0 : -1;
    ring = malloc(RING_BYTES);
    if (!ring) return -2;
    if (sceKernelCreateLwMutex(&mx, "ps2rc_gxq_mx", 0, 0, NULL) < 0) return -3;
    mx_ok = 1;
    ev = sceKernelCreateEventFlag("ps2rc_gxq_ev", 0, 0, NULL);
    if (ev < 0) return -4;
    th = sceKernelCreateThread("ps2rc_gxq", consumer, 0x10000100, 256 * 1024, 0, 0x20000 /* core 1 */, NULL);
    if (th < 0) return -5;
    running = 1;
    if (sceKernelStartThread(th, 0, NULL) < 0) { running = 0; return -6; }
    started = 1;
    return 0;
}

/* 064: an open batch entry (w3d_be_vita.c) is committed before any other entry is taken and before a sync */
static void (*pre_alloc)(void);
static int in_pre;
void gxq_set_pre_alloc(void (*f)(void)) { pre_alloc = f; }
static void pre_run(void) { if (pre_alloc && !in_pre) { in_pre = 1; pre_alloc(); in_pre = 0; } }
void *gxq_alloc(GxqFn fn, uint32_t bytes)
{
    pre_run();
    uint32_t need = (uint32_t)((sizeof(Hdr) + bytes + 7u) & ~7u);
    for (;;) {
        uint32_t h = head, t = tail;
        if (h + need + sizeof(Hdr) > RING_BYTES) {             /* no room before the end: wrap (needs tail > 0) */
            if (t != 0 && t <= h) {
                ((Hdr *)(ring + h))->size = 0;
                __sync_synchronize();
                head = 0;
                sceKernelSetEventFlag(ev, 1);
                continue;
            }
        } else {
            uint32_t free_ = t > h ? t - h : RING_BYTES - h + t;
            if (free_ > need + sizeof(Hdr)) {
                Hdr *e = (Hdr *)(ring + h);
                e->size = need;
                e->fn = fn;
                pending = h;
                pending_size = need;
                return e + 1;
            }
        }
        n_full++;                                              /* full: let the consumer catch up */
        uint64_t t0 = now_us();
        sceKernelSetEventFlag(ev, 1);
        { VITA_CURFN_PUSH(0xF0000002u); sceKernelDelayThread(100); VITA_CURFN_POP(); }
        wait_us += now_us() - t0;
    }
}

void gxq_commit(void)
{
    __sync_synchronize();
    head = (pending + pending_size) % RING_BYTES;
    if (lazysig < 0) { const char *e = getenv("HLE_GXQ_LAZYSIG"); lazysig = e && *e ? atoi(e) != 0 : 1; }
    __sync_synchronize();
    if (!lazysig || c_idle) { sceKernelSetEventFlag(ev, 1); n_sig++; }
}

/* 064: publish the pending entry with a smaller payload than gxq_alloc reserved */
void gxq_commit_size(uint32_t bytes)
{
    uint32_t need = (uint32_t)((sizeof(Hdr) + bytes + 7u) & ~7u);
    if (need < pending_size) { pending_size = need; ((Hdr *)(ring + pending))->size = need; }
    gxq_commit();
}
void gxq_sync(void)
{
    if (!gxq_on()) return;
    pre_run();
    uint64_t t0 = now_us();
    sceKernelSetEventFlag(ev, 1);
    { VITA_CURFN_PUSH(0xF0000002u); while (tail != head) sceKernelDelayThread(50); VITA_CURFN_POP(); }
    gxq_lock();                                                /* the last command has left GXM */
    gxq_unlock();
    wait_us += now_us() - t0;
}

void gxq_stop(void)
{
    if (!started) return;
    gxq_sync();
    running = 0;
    sceKernelSetEventFlag(ev, 1);
    sceKernelWaitThreadEnd(th, NULL, NULL);
    sceKernelDeleteThread(th);
    started = 0;
}

const char *gxq_stats_line(double frames)
{
    static char b[320];
    if (frames <= 0) frames = 1;
    snprintf(b, sizeof b, "render thread busy %.2f ms, game-thread waits %.2f ms per frame; %.0f commands/frame, %llu "
             "ring-full waits; %.0f wake-ups/frame (lazy %d)", (double)(busy_us - b0) / frames / 1000.0,
             (double)(wait_us - w0) / frames / 1000.0, (double)(n_cmd - c0) / frames, (unsigned long long)(n_full - f0),
             (double)(n_sig - s0) / frames, lazysig);
    b0 = busy_us; w0 = wait_us; c0 = n_cmd; f0 = n_full; s0 = n_sig;
    return b;
}
