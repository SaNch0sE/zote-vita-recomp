/* zoe_snd_vita.c - the sound in real time on the Vita (the driver itself: src/zoe_sound.c).
 *
 * zoe_sound (the fourth core if it can be had, else core 2, above the other work there) runs 5 ms steps of the driver whenever less than AHEAD is waiting to be
 * played; zoe_snd_disc reads what the driver wants from the disc, so that a slow card never stops the music. The game's
 * thread only queues commands. With sound the game is paced (vita_paced, hle_vita_bare.c): it may be late, never early. */
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include "hle.h"
#include "svc_audio_out.h"
#include "zoe_sound.h"

#define AHEAD 1440u                                      /* frames: 30 ms */

extern int vita_paced;
int vita_spare_core(void);                               /* hle_vita_bare.c */
extern volatile int vita_hurry;
static volatile unsigned played, slow, dry;
static volatile uint64_t busy_us;
static volatile unsigned max_us;

static volatile uint32_t hurried;                        /* steps done in the start */
void vita_hurry_wait(void)                               /* else the game would go round and round waiting for the sound's data */
{
    for (int i = 0; i < 400 && vita_hurry && (hurried < (uint32_t)(hle_vtime / (EE_HZ / 200u)) || zoe_snd_loading()); i++) sceKernelDelayThread(50);
}

static int sound_thread(SceSize n, void *p)
{
    static int16_t out[ZOE_SND_FRAMES * 2];
    (void)n; (void)p;
    for (;;) {
        if (vita_hurry) {                                /* the game's start runs faster than time, the driver with it, unheard */
            if (hurried < (uint32_t)(hle_vtime / (EE_HZ / 200u))) { hurried++; zoe_snd_step(out); } else sceKernelDelayThread(200);
            continue;
        }
        uint32_t level = svc_audio_out_level();
        if (level >= AHEAD) { sceKernelDelayThread(1000); continue; }
        if (!level && played) dry++;
        uint64_t t = sceKernelGetProcessTimeWide();
        zoe_snd_step(out);
        unsigned us = (unsigned)(sceKernelGetProcessTimeWide() - t);
        svc_audio_out_push(out, ZOE_SND_FRAMES);
        if (played++) {                                  /* the first one starts the driver */
            busy_us += us;
            if (us > max_us) max_us = us;
            if (us > 5000) slow++;
        }
    }
    return 0;
}

static int disc_thread(SceSize n, void *p)
{
    (void)n; (void)p;
    for (;;) if (!zoe_snd_load()) sceKernelDelayThread(vita_hurry ? 300 : 4000);
    return 0;
}

static int run(const char *name, SceKernelThreadEntry fn, int priority, unsigned stack, int core)
{
    SceUID t = sceKernelCreateThread(name, fn, priority, stack, 0, core, NULL);
    return t < 0 ? t : sceKernelStartThread(t, 0, NULL);
}

/* What the game itself reads: zoe_jsif.c */
static SceUID read_sema = -1;
static int read_thread(SceSize n, void *p)
{
    (void)n; (void)p;
    for (;;) { sceKernelWaitSema(read_sema, 1, NULL); zoe_disc_load(); }
    return 0;
}
void zoe_disc_wake(void)
{
    if (read_sema < 0) {
        int core = vita_spare_core(), r;
        read_sema = sceKernelCreateSema("zoe_read", 0, 0, 4, NULL);
        if (read_sema < 0 || (r = run("zoe_read", read_thread, core != SCE_KERNEL_CPU_MASK_USER_2 ? 112 : 0x10000100 - 8, 0x4000, core)) < 0) { LOG("FATAL: no thread to read with\n"); hle_exit(4); }
    }
    sceKernelSignalSema(read_sema, 1);
}
void zoe_disc_wait(void) { sceKernelDelayThread(100); }
int zoe_disc_may_be_late(void) { return zoe_snd_real_time && !vita_hurry; }
uint64_t zoe_disc_us(void) { return sceKernelGetProcessTimeWide(); }

int zoe_snd_platform_start(void)
{
    if (svc_audio_out_init(0x10000100 - 32) < 0) { LOG("sound: no audio port; the game goes on without it\n"); return 0; }
    zoe_snd_real_time = 1;
    vita_paced = 1;
    /* on the fourth core they share with the system's threads, not with the drawing: there before most of those (64 is the first, 160 the usual) */
    int core = vita_spare_core(), own = core != SCE_KERNEL_CPU_MASK_USER_2;
    int a = run("zoe_sound", sound_thread, own ? 80 : 0x10000100 - 16, 0x20000, core);
    int b = run("zoe_snd_disc", disc_thread, own ? 112 : 0x10000100 + 16, 0x4000, core);
    if (a < 0 || b < 0) { LOG("FATAL: sound threads: %08x %08x\n", (unsigned)a, (unsigned)b); hle_exit(4); }
    return 1;
}

static int load_thread(SceSize n, void *p)               /* --snd 2: works as long as the sound does (950 us in 5 ms, outdoors), and makes none */
{
    static volatile uint32_t mem[32 << 10];
    uint32_t i = 0;
    (void)n; (void)p;
    for (;;) {
        uint64_t t = sceKernelGetProcessTimeWide();
        while (sceKernelGetProcessTimeWide() - t < 950) for (int k = 0; k < 256; k++, i += 9) mem[i & ((32 << 10) - 1)] += i;
        sceKernelDelayThread(5000 - 950);
    }
    return 0;
}
void zoe_snd_platform_load(void) { int core = vita_spare_core(); run("zoe_load", load_thread, core != SCE_KERNEL_CPU_MASK_USER_2 ? 80 : 0x10000100 - 16, 0x4000, core); }

void zoe_snd_platform_report(void)
{
    if (played > 1)
        LOG("sound: %u us per 5 ms step on average, at most %u, %u over 5 ms; the output ran dry %u times\n",
            (unsigned)(busy_us / (played - 1)), max_us, slow, dry);
}
