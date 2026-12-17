/* vita_cpuload.c - per-core and per-thread CPU load report for the Vita HLE .
 * Per thread also the CPU affinity mask and core changes (migrations) per window; the
 * main thread's mask at start; "ours by last core" says how many threads are not pinned to one core (then it is only
 * an approximation). activeCpuMask 000f0000 is normal: user cores are bits 16..19 (SCE_KERNEL_CPU_MASK_USER_0 0x10000).
 *
 * Why: the g_cur_fn sampler (vita_sampler.c) shows WHERE the main thread spends its time, not HOW BUSY each core is.
 * This file answers: is core 0 really at 100 %? how much does the main thread wait? what do gxq (core 1), audio,
 * the disc stream, the sampler and the system use? did the ARM clock drop after a resume?
 *
 * Sources (public): sceKernelGetThreadInfo runClocks / lastExecutedCpuId per period (pattern of a public PS2 port,
 * DBZ-IW runtime/plat_vita.c:132-153); sceKernelGetSystemInfo per-core idle clocks; process-wide thread event handler
 * (thid 0x10027) from vita-headers thread.h. Units: runClocks and idleClock are microseconds (as DBZ uses them against
 * wall microseconds) - if the per-core numbers come out outside 0..100 the raw deltas are printed instead.
 *
 * Threading: the event handler only claims a slot (atomic); everything else runs on the main thread (start, tick,
 * final). Report cost: one sceKernelGetThreadInfo per watched thread every window.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include "vita_cpuload.h"

void hle_logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
double hle_host_seconds(void);
extern uint64_t hle_mainloop_iters;

#define CL_MAX 64
#define CL_ALL_THREADS 0x10027                       /* thread.h: "Use 0x10027 to target all threads in the process" */
#define CL_EV_START 0x00000004                       /* SCE_KERNEL_THREAD_EVENT_TYPE_START */

typedef struct {
    volatile int id;                                 /* SceUID; 0 = slot claimed but not filled yet */
    char name[32];
    uint64_t run_start, run_prev;                    /* runClocks at registration / at the previous report */
    uint32_t pre_prev;                               /* intr + thread preemptions at the previous report */
    uint32_t chg_start, chg_prev;                    /* changeCpuCount (core migrations) at registration / previous */
    int gone;                                        /* sceKernelGetThreadInfo failed (thread exited) */
} ClThr;

static ClThr cl_thr[CL_MAX];
static volatile int cl_n;                            /* claimed slots */
static volatile int cl_overflow;
static int cl_on = -1;
static int cl_win_s = 10;
static int cl_evh = -1;
static double cl_t_start, cl_t_prev;
static uint64_t cl_it_start, cl_it_prev;
static SceKernelSystemInfo cl_sys_start, cl_sys_prev;
static int cl_sys_ok;

static int cl_info(int thid, SceKernelThreadInfo *info)
{
    memset(info, 0, sizeof *info);
    info->size = sizeof *info;
    return sceKernelGetThreadInfo(thid, info);
}

/* claim a slot; baseline 0 for a thread that has just started, else its current runClocks */
static int cl_add(int thid, int from_handler)
{
    if (thid <= 0) return -1;
    int n = cl_n < CL_MAX ? cl_n : CL_MAX;
    for (int i = 0; i < n; i++)
        if (cl_thr[i].id == thid) return i;
    int k = __atomic_fetch_add(&cl_n, 1, __ATOMIC_ACQ_REL);
    if (k >= CL_MAX) { cl_overflow = 1; return -1; }
    cl_thr[k].run_start = cl_thr[k].run_prev = 0;
    cl_thr[k].pre_prev = 0;
    cl_thr[k].chg_start = cl_thr[k].chg_prev = 0;
    cl_thr[k].gone = 0;
    cl_thr[k].name[0] = 0;
    if (!from_handler) {
        SceKernelThreadInfo info;
        if (cl_info(thid, &info) >= 0) {
            cl_thr[k].run_start = cl_thr[k].run_prev = info.runClocks;
            cl_thr[k].pre_prev = info.intrPreemptCount + info.threadPreemptCount;
            cl_thr[k].chg_start = cl_thr[k].chg_prev = (uint32_t)info.changeCpuCount;
            memcpy(cl_thr[k].name, info.name, sizeof cl_thr[k].name);
            cl_thr[k].name[sizeof cl_thr[k].name - 1] = 0;
        }
    }
    __atomic_store_n(&cl_thr[k].id, thid, __ATOMIC_RELEASE);
    return k;
}

static int cl_event(SceInt32 type, SceUID thid, SceInt32 arg, void *common)
{
    (void)arg; (void)common;
    if (type & CL_EV_START) cl_add(thid, 1);
    return 0;
}

int vita_cpuload_on(void) { return cl_on > 0; }

int vita_cpuload_watch(int thid)
{
    if (cl_on <= 0) return -1;
    return cl_add(thid, 0);
}

static int cl_sysinfo(SceKernelSystemInfo *s)
{
    memset(s, 0, sizeof *s);
    s->size = sizeof *s;
    return sceKernelGetSystemInfo(s);
}

void vita_cpuload_start(void)
{
    if (cl_on >= 0) return;
    const char *e = getenv("HLE_CPULOAD"), *w = getenv("HLE_CPULOAD_S");
    cl_on = e && *e ? atoi(e) != 0 : 1;
    if (!cl_on) { hle_logf("vita cpu: off (HLE_CPULOAD=0)\n"); return; }
    if (w && *w) { cl_win_s = atoi(w); if (cl_win_s < 1) cl_win_s = 1; }
    cl_t_start = cl_t_prev = hle_host_seconds();
    cl_it_start = cl_it_prev = hle_mainloop_iters;
    cl_sys_ok = cl_sysinfo(&cl_sys_start) >= 0;
    cl_sys_prev = cl_sys_start;
    cl_add(sceKernelGetThreadId(), 0);
    SceKernelThreadInfo mi;
    int maff = cl_info(sceKernelGetThreadId(), &mi) >= 0 ? mi.currentCpuAffinityMask : -1;
    cl_evh = sceKernelRegisterThreadEventHandler("ps2rc_cpuload", CL_ALL_THREADS, CL_EV_START, cl_event, NULL);
    hle_logf("vita cpu: on, report every %d s; system info %s (active cpu mask %08x); thread start events %s (%08x); "
             "main thread %08x (cpu affinity %x)\n", cl_win_s, cl_sys_ok ? "ok" : "FAILED", (unsigned)cl_sys_start.activeCpuMask,
             cl_evh >= 0 ? "ok" : "FAILED - only vita_cpuload_watch() threads", (unsigned)cl_evh,
             (unsigned)sceKernelGetThreadId(), (unsigned)maff);
}

typedef struct { int slot; uint64_t d; uint32_t pre, chg; int core, aff; } ClRow;

/* 1 = the mask allows exactly one user core (bits 16..19) */
static int cl_pinned(int aff) { unsigned u = ((unsigned)aff >> 16) & 0xFu; return u && !(u & (u - 1)); }

static void cl_report(int total)
{
    double now = hle_host_seconds();
    double t_base = total ? cl_t_start : cl_t_prev;
    uint64_t it = hle_mainloop_iters - (total ? cl_it_start : cl_it_prev);
    double wall_us = (now - t_base) * 1e6;
    if (wall_us <= 0.0) return;

    /* cores: whole system (idle clocks of every process) */
    char cores[160] = "n/a";
    SceKernelSystemInfo s;
    if (cl_sys_ok && cl_sysinfo(&s) >= 0) {
        const SceKernelSystemInfo *b = total ? &cl_sys_start : &cl_sys_prev;
        int o = 0, sane = 1;
        double busy[4];
        for (int c = 0; c < 4; c++) {
            double idle = (double)(s.cpuInfo[c].idleClock - b->cpuInfo[c].idleClock);
            busy[c] = 100.0 * (1.0 - idle / wall_us);
            if (busy[c] < -5.0 || busy[c] > 105.0) sane = 0;
        }
        for (int c = 0; c < 4; c++) {
            if (sane)
                o += snprintf(cores + o, sizeof cores - o, "%s%.0f", c ? "/" : "", busy[c] < 0 ? 0.0 : busy[c] > 100 ? 100.0 : busy[c]);
            else
                o += snprintf(cores + o, sizeof cores - o, "%sidle+%llu", c ? "/" : "",
                              (unsigned long long)(s.cpuInfo[c].idleClock - b->cpuInfo[c].idleClock));
        }
        o += snprintf(cores + o, sizeof cores - o, "%s; switches/s", sane ? " %" : " (raw, units?)");
        for (int c = 0; c < 4; c++)
            o += snprintf(cores + o, sizeof cores - o, " %.0f",
                          (double)(s.cpuInfo[c].threadSwitchCount - b->cpuInfo[c].threadSwitchCount) * 1e6 / wall_us);
        if (!total) cl_sys_prev = s;
    }
    hle_logf("vita cpu %s: %.1f s, %llu main-loop it (%.2f ms/it wall); cores busy %s; clocks arm %d bus %d gpu %d xbar %d MHz%s\n",
             total ? "TOTAL" : "window", wall_us / 1e6, (unsigned long long)it, it ? wall_us / 1e3 / (double)it : 0.0, cores,
             scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency(),
             scePowerGetGpuXbarClockFrequency(), cl_overflow ? "; thread table FULL" : "");

    /* threads of this process */
    ClRow rows[CL_MAX];
    int m = 0, unpinned = 0, n = cl_n < CL_MAX ? cl_n : CL_MAX;
    double ours[4] = {0, 0, 0, 0};
    for (int i = 0; i < n; i++) {
        int id = __atomic_load_n(&cl_thr[i].id, __ATOMIC_ACQUIRE);
        if (!id || cl_thr[i].gone) continue;
        SceKernelThreadInfo info;
        if (cl_info(id, &info) < 0) { cl_thr[i].gone = 1; continue; }
        if (!cl_thr[i].name[0]) { memcpy(cl_thr[i].name, info.name, sizeof cl_thr[i].name); cl_thr[i].name[31] = 0; }
        uint64_t base = total ? cl_thr[i].run_start : cl_thr[i].run_prev;
        uint32_t pre = info.intrPreemptCount + info.threadPreemptCount;
        rows[m].slot = i;
        rows[m].d = info.runClocks - base;
        rows[m].pre = total ? pre : pre - cl_thr[i].pre_prev;
        rows[m].core = info.lastExecutedCpuId;
        rows[m].aff = info.currentCpuAffinityMask;
        rows[m].chg = (uint32_t)info.changeCpuCount - (total ? cl_thr[i].chg_start : cl_thr[i].chg_prev);
        if (!cl_pinned(rows[m].aff)) unpinned++;
        if (rows[m].core >= 0 && rows[m].core < 4) ours[rows[m].core] += 100.0 * (double)rows[m].d / wall_us;
        if (!total) { cl_thr[i].run_prev = info.runClocks; cl_thr[i].pre_prev = pre; cl_thr[i].chg_prev = (uint32_t)info.changeCpuCount; }
        m++;
    }
    for (int a = 0; a < m; a++)                       /* few rows: selection sort by CPU time */
        for (int b = a + 1; b < m; b++)
            if (rows[b].d > rows[a].d) { ClRow t = rows[a]; rows[a] = rows[b]; rows[b] = t; }
    char line[640];
    int o = 0, shown = 0;
    for (int a = 0; a < m; a++) {
        double pct = 100.0 * (double)rows[a].d / wall_us;
        if (pct < 0.5 && shown >= 4) continue;
        o += snprintf(line + o, sizeof line - o, " %s %.1f%% c%d (%.2f ms/it, pre %u, mig %u, aff %x)", cl_thr[rows[a].slot].name, pct,
                      rows[a].core, it ? (double)rows[a].d / 1e3 / (double)it : 0.0, (unsigned)rows[a].pre,
                      (unsigned)rows[a].chg, (unsigned)rows[a].aff);
        if (++shown % 4 == 0) { hle_logf("vita cpu thr:%s\n", line); o = 0; }
    }
    if (o) hle_logf("vita cpu thr:%s\n", line);
    hle_logf("vita cpu ours by last core: c0 %.0f%% c1 %.0f%% c2 %.0f%% c3 %.0f%% (%d threads watched, %d not pinned to one core%s)\n",
             ours[0], ours[1], ours[2], ours[3], m, unpinned, unpinned ? ": approximate, see mig" : "");
    if (!total) { cl_t_prev = now; cl_it_prev = hle_mainloop_iters; }
}

void vita_cpuload_tick(void)
{
    if (cl_on <= 0) return;
    if (hle_host_seconds() - cl_t_prev >= (double)cl_win_s) cl_report(0);
}

void vita_cpuload_final(void)
{
    if (cl_on <= 0) return;
    cl_report(0);
    cl_report(1);
    if (cl_evh >= 0) { sceKernelUnregisterThreadEventHandler(cl_evh); cl_evh = -1; }
}
