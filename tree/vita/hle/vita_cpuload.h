/* vita_cpuload.h - per-core and per-thread CPU load report for the Vita HLE.
 *
 * Every HLE_CPULOAD_S seconds (default 10) and at exit the log gets:
 *   vita cpu: ... cores busy a/b/c/d %   (from sceKernelGetSystemInfo idle clocks: whole system, all processes)
 *   vita cpu thr: <thread> <share of wall time> c<last core> (<CPU ms per main-loop iteration>, pre <preemptions>) ...
 * Threads are found by a process-wide thread event handler (START events) plus explicit vita_cpuload_watch().
 * HLE_CPULOAD=0 turns it off. No per-frame cost apart from one clock read in vita_cpuload_tick().
 */
#ifndef VITA_CPULOAD_H
#define VITA_CPULOAD_H
#include <stdint.h>

void vita_cpuload_start(void);        /* main thread, as early as possible in main(): watches the calling thread */
int  vita_cpuload_watch(int thid);    /* add a thread created before start (or when the event handler failed) */
void vita_cpuload_tick(void);         /* main thread, frame end: reports when the window is over */
void vita_cpuload_final(void);        /* at exit: last window + totals since start */
int  vita_cpuload_on(void);

#endif
