/* zoe_mate_vita.c - a hand for the game's thread on the fourth core (src/zoe_parts.c says what it does).
 *
 * Only with the CapUnlocker plugin: without it the other cores have enough to do. Above the checks ahead of the drawing, which share the core and can wait,
 * and below the sound, which cannot. The system's own threads are at 160 there: whoever comes after them starts milliseconds late in every other pass. */
#include <psp2/kernel/threadmgr.h>
#include "hle.h"

int vita_spare_core(void);                               /* hle_vita_bare.c */
static SceUID go = -1;
static void (*what)(void);

static int loop(SceSize n, void *a)
{
    (void)n; (void)a;
    uint32_t s;                                          /* it rounds as the game's thread does: toward zero, and no tiny numbers */
    __asm__ volatile("vmrs %0, fpscr" : "=r"(s));
    s |= (3u << 22) | (1u << 24);
    __asm__ volatile("vmsr fpscr, %0" : : "r"(s));
    for (;;) { sceKernelWaitSema(go, 1, NULL); what(); }
    return 0;
}

int zoe_mate_run(void (*fn)(void))
{
    static int state;                                    /* 1: there, -1: not to be had */
    if (!state) {
        state = -1;
        if (vita_spare_core() == SCE_KERNEL_CPU_MASK_SYSTEM) {
            go = sceKernelCreateSema("zoe_mate", 0, 0, 1, NULL);
            SceUID t = go < 0 ? go : sceKernelCreateThread("zoe_mate", loop, 96, 0x4000, 0, SCE_KERNEL_CPU_MASK_SYSTEM, NULL);
            if (t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0) state = 1;
            LOG("vita: a mate for the game's thread: %s (%08x)\n", state > 0 ? "yes" : "no", (unsigned)t);
        }
    }
    if (state < 0) return 0;
    what = fn;
    return sceKernelSignalSema(go, 1) >= 0;
}
