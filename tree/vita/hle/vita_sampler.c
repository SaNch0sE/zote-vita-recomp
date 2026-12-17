/* vita_sampler.c - sampling profiler of the translated guest code.
 *
 * The generated code (lever "fidst") keeps the innermost guest
 * function's id in g_cur_fn (entry address; overlays (N << 28) | addr; 0 = none yet; 0xF0000000.. = ours). A thread
 * on core 2 reads it every HLE_SAMPLER_US microseconds (default 1000) into a histogram; the main thread prints the
 * top 50 (share of samples, ms per main-loop iteration) every ~10 s (vita_sampler_tick from the frame end) and at exit.
 * Our own marks while the main thread waits: 0xF0000001 pacing sleep, 0xF0000002 gxq waits (render-thread queue).
 * The value travels with the guest thread: hle_plat_ctx_swap saves / restores it around a fiber switch.
 * HLE_SAMPLER=0: off. Builds without fidst (no g_cur_fn): off by itself.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <psp2/kernel/threadmgr.h>
#include "hle.h"
#include "vita_sampler.h"

extern volatile uint32_t g_cur_fn __attribute__((weak));
extern uint64_t hle_mainloop_iters;

#define SM_N 16384                                   /* open addressing, power of two */
typedef struct { uint32_t id, n, prev; } SmEnt;
static SmEnt sm_tab[SM_N];
static volatile uint64_t sm_total, sm_full;
static uint64_t sm_total_prev, sm_iter_prev;
static double sm_t_prev;
static int sm_on = -1, sm_us = 1000;
static SceUID sm_thid = -1;
static volatile int sm_stop;
static int sm_thread_entry_tracked;
void vita_cpu_track(const char *name);

static void sm_add(uint32_t id)
{
    uint32_t h = (id * 2654435761u) >> 18;           /* 14 bits */
    for (int k = 0; k < 64; k++, h = (h + 1) & (SM_N - 1)) {
        if (sm_tab[h].id == id) { sm_tab[h].n++; return; }
        if (!sm_tab[h].id && !sm_tab[h].n) { sm_tab[h].id = id; sm_tab[h].n = 1; return; }
    }
    sm_full++;
}

static int sm_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    if (!sm_thread_entry_tracked) { sm_thread_entry_tracked = 1; vita_cpu_track("sampler"); }
    while (!sm_stop) {
        sceKernelDelayThread((SceUInt)sm_us);
        uint32_t id = g_cur_fn;
        sm_add(id ? id : 0xF0000000u);               /* 0: before the first generated function */
        sm_total++;
    }
    return 0;
}

int vita_sampler_on(void) { return sm_on > 0; }

void vita_sampler_start(void)
{
    vita_cpu_track("main");
    if (sm_on >= 0) return;
    const char *e = getenv("HLE_SAMPLER"), *u = getenv("HLE_SAMPLER_US");
    sm_on = (e && *e ? atoi(e) != 0 : 1) && &g_cur_fn != NULL;
    if (u && *u) { sm_us = atoi(u); if (sm_us < 200) sm_us = 200; }
    if (!sm_on) {
        LOG("vita sampler: off (%s)\n", &g_cur_fn ? "HLE_SAMPLER=0" : "no g_cur_fn: objects without fidst");
        return;
    }
    sm_thid = sceKernelCreateThread("ps2rc_sampler", sm_thread, 0x10000100 - 8, 16 * 1024, 0, 0x40000, NULL);
    int rc = sm_thid >= 0 ? sceKernelStartThread(sm_thid, 0, NULL) : sm_thid;
    if (rc < 0) { sm_on = 0; LOG("vita sampler: thread FAILED (%08x)\n", (unsigned)rc); return; }
    sm_t_prev = hle_host_seconds();
    LOG("vita sampler: on, every %d us on core 2 (g_cur_fn = innermost guest function; F0000001 pacing, F0000002 gxq "
        "wait); top 50 every ~10 s and at exit\n", sm_us);
}

/* CPU share per thread (public SceKernelThreadInfo.runClocks + lastExecutedCpuId):
   threads register themselves (vita_cpu_track from the thread); the window prints busy % of wall time and the core */
#define CT_N 16
static struct { SceUID id; char name[24]; uint64_t run0; } ct[CT_N];
static int ct_n;
static double ct_t0;
void vita_cpu_track(const char *name)
{
    if (ct_n >= CT_N) return;
    SceUID id = sceKernelGetThreadId();
    for (int i = 0; i < ct_n; i++) if (ct[i].id == id) return;
    ct[ct_n].id = id;
    snprintf(ct[ct_n].name, sizeof ct[ct_n].name, "%s", name);
    ct[ct_n].run0 = 0;
    ct_n++;
}
static void ct_report(void)
{
    double now = hle_host_seconds(), dt = now - ct_t0;
    if (ct_t0 <= 0 || dt <= 0) { ct_t0 = now; return; }
    char line[600];
    size_t o = 0;
    for (int i = 0; i < ct_n; i++) {
        SceKernelThreadInfo ti;
        memset(&ti, 0, sizeof ti);
        ti.size = sizeof ti;
        if (sceKernelGetThreadInfo(ct[i].id, &ti) < 0) continue;
        uint64_t run = (uint64_t)ti.runClocks;
        double busy = ct[i].run0 ? (double)(run - ct[i].run0) / 1e6 / dt * 100.0 : -1.0;
        ct[i].run0 = run;
        if (busy >= 0.0)
            o += (size_t)snprintf(line + o, sizeof line - o, " %s %.1f%% (core %d)", ct[i].name, busy, (int)ti.lastExecutedCpuId);
    }
    ct_t0 = now;
    if (o) LOG("vita cpu:%s\n", line);
}

static void sm_name(uint32_t id, char *b, size_t n)
{
    if (id == 0xF0000000u) snprintf(b, n, "(no guest fn yet)");
    else if (id == 0xF0000001u) snprintf(b, n, "hle.pace_sleep");
    else if (id == 0xF0000002u) snprintf(b, n, "hle.gxq_wait");
    else if (id == 0xF0000010u) snprintf(b, n, "hle.w3d_hook");
    else if (id == 0xF0000011u) snprintf(b, n, "hle.w3d_flush");
    else if (id == 0xF0000012u) snprintf(b, n, "hle.w3d_me_flush");
    else if (id >= 0xF0100000u) snprintf(b, n, "hook_%07x", id & 0x0FFFFFFFu);   /* bind.py --fidst: an HLE hook */
    else if (id >> 28) snprintf(b, n, "ov%u_fn_%08x", id >> 28, id & 0x0FFFFFFFu);
    else snprintf(b, n, "fn_%08x", id);
}

static void sm_report(int final)
{
    static int idx[SM_N];
    uint64_t tot = sm_total, its = hle_mainloop_iters;
    double now = hle_host_seconds();
    uint64_t dn = final ? tot : tot - sm_total_prev, di = final ? its : its - sm_iter_prev;
    double dt = now - sm_t_prev;
    if (!dn) return;
    int m = 0;
    for (int i = 0; i < SM_N; i++) {
        uint32_t c = sm_tab[i].n, d = final ? c : c - sm_tab[i].prev;
        if (d) idx[m++] = i;
    }
    /* partial selection of the top 50 by delta */
    int top = m < 50 ? m : 50;
    for (int a = 0; a < top; a++) {
        int best = a;
        for (int b = a + 1; b < m; b++) {
            uint32_t db = final ? sm_tab[idx[b]].n : sm_tab[idx[b]].n - sm_tab[idx[b]].prev;
            uint32_t dbest = final ? sm_tab[idx[best]].n : sm_tab[idx[best]].n - sm_tab[idx[best]].prev;
            if (db > dbest) best = b;
        }
        int t = idx[a]; idx[a] = idx[best]; idx[best] = t;
    }
    double ms_per_sample = dt > 0 ? dt * 1e3 / (double)dn : 0.0;
    LOG("vita sampler %s: %llu samples (%.2f ms each), %llu main-loop iterations, %d functions seen, %llu table full\n",
        final ? "TOTAL" : "window", (unsigned long long)dn, ms_per_sample, (unsigned long long)di, m,
        (unsigned long long)sm_full);
    char line[1024];
    size_t o = 0;
    for (int a = 0; a < top; a++) {
        uint32_t d = final ? sm_tab[idx[a]].n : sm_tab[idx[a]].n - sm_tab[idx[a]].prev;
        char nm[40];
        sm_name(sm_tab[idx[a]].id, nm, sizeof nm);
        double pct = 100.0 * (double)d / (double)dn;
        double ms_it = di && !final ? (double)d * ms_per_sample / (double)di : 0.0;
        o += (size_t)snprintf(line + o, sizeof line - o, " %s %.1f%%", nm, pct);
        if (ms_it > 0.0) o += (size_t)snprintf(line + o, sizeof line - o, " (%.2f ms/it)", ms_it);
        if ((a % 6) == 5 || a == top - 1) { LOG("vita sampler top:%s\n", line); o = 0; }
    }
    if (!final) {
        for (int i = 0; i < SM_N; i++) sm_tab[i].prev = sm_tab[i].n;
        sm_total_prev = tot; sm_iter_prev = its; sm_t_prev = now;
    }
}

void vita_sampler_tick(void)
{
    (void)ct_report;                                          /* superseded by vita_cpuload.c */
    if (sm_on <= 0) return;
    if (hle_host_seconds() - sm_t_prev >= 10.0) sm_report(0);
}

void vita_sampler_final(void)
{
    if (sm_on <= 0) return;
    sm_report(0);
    sm_report(1);
}
