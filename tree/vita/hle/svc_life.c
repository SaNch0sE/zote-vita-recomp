/* svc_life.c - see svc_life.h. Event mapping is a hypothesis, to be measured on the device.
 * SVC_MUTANT 5 (negative control): power flags with both suspend and resume map resume first. */
#include "svc_life.h"

#ifndef SVC_MUTANT
#define SVC_MUTANT 0
#endif

#define CTRL_INTERCEPTED 0x00010000u
#define APPMGR_ON_RESUME 0x10000003u
#define PWR_SUSPEND (0x00400000u | 0x00010000u)                 /* APP_SUSPEND | SYSTEM_SUSPEND */
#define PWR_RESUME (0x00200000u | 0x00040000u | 0x00000080u)    /* APP_RESUME | SYSTEM_RESUME | AFTER_SYSTEM_RESUME */

int svc_life_map(int src, uint32_t v, int *prev, int ev[2])
{
    int n = 0;
    if (src == SVC_SRC_CTRL) {
        int now = (v & CTRL_INTERCEPTED) != 0;
        if (now && !*prev) ev[n++] = LIFE_EV_DEACTIVATE;
        if (!now && *prev) ev[n++] = LIFE_EV_ACTIVATE;
        *prev = now;
    } else if (src == SVC_SRC_APPMGR) {
        if (v == APPMGR_ON_RESUME) ev[n++] = LIFE_EV_RESUME;
    } else if (src == SVC_SRC_POWER) {
#if SVC_MUTANT == 5
        if (v & PWR_RESUME) ev[n++] = LIFE_EV_RESUME;
        if (v & PWR_SUSPEND) ev[n++] = LIFE_EV_SUSPEND;
#else
        if (v & PWR_SUSPEND) ev[n++] = LIFE_EV_SUSPEND;
        if (v & PWR_RESUME) ev[n++] = LIFE_EV_RESUME;
#endif
    }
    return n;
}

#ifdef __vita__
#include <psp2/appmgr.h>
#include <psp2/power.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include "svc_pad.h"
#include "svc_audio_out.h"

static LifeCore g_life;
static int g_prev_int;
static uint32_t g_gen;
static volatile uint32_t g_power_flags;          /* OR-ed by the power callback, consumed by svc_life_poll */

static int power_cb(int notify_id, int notify_count, int power_info, void *common)
{
    (void)notify_id;
    (void)notify_count;
    (void)common;
    __atomic_fetch_or(&g_power_flags, (uint32_t)power_info, __ATOMIC_ACQ_REL);
    return 0;
}

void svc_life_init(void)
{
    life_init(&g_life);
    SceUID cb = sceKernelCreateCallback("svc_life_power", 0, power_cb, NULL);
    if (cb >= 0) scePowerRegisterCallback(cb);
}

static void apply(int ev)
{
    LifeOut o;
    life_event(&g_life, ev, &o);
    svc_pad_set_focus(o.pad_focus);
    svc_audio_out_set_mute(o.audio_mute);
    if (g_life.gen != g_gen) { g_gen = g_life.gen; svc_audio_out_flush(); }
}

void svc_life_poll(void)
{
    int ev[2], n;
    sceKernelCheckCallback();
    uint32_t pf = __atomic_exchange_n(&g_power_flags, 0u, __ATOMIC_ACQ_REL);
    if (pf) { n = svc_life_map(SVC_SRC_POWER, pf, &g_prev_int, ev); for (int i = 0; i < n; i++) apply(ev[i]); }
    SceAppMgrSystemEvent se;
    while (sceAppMgrReceiveSystemEvent(&se) >= 0) {
        n = svc_life_map(SVC_SRC_APPMGR, (uint32_t)se.systemEvent, &g_prev_int, ev);
        for (int i = 0; i < n; i++) apply(ev[i]);
    }
    n = svc_life_map(SVC_SRC_CTRL, svc_pad_last_buttons(), &g_prev_int, ev);
    for (int i = 0; i < n; i++) apply(ev[i]);
    LifeOut o;
    SceUInt64 p = sceKernelGetProcessTimeWide();
    life_step(&g_life, p, p, &o);                 /* wall clock not needed: the policy uses process time only */
}

int svc_life_mc_allowed(void) { return life_active(&g_life); }
int svc_life_quit_requested(void) { return g_life.quit || g_life.failure; }
#endif
