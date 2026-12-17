/* vita_sampler.h - sampling profiler of g_cur_fn (vita_sampler.c) and the wait marks */
#ifndef VITA_SAMPLER_H
#define VITA_SAMPLER_H
#include <stdint.h>
extern volatile uint32_t g_cur_fn __attribute__((weak));
void vita_sampler_start(void);
void vita_sampler_tick(void);                /* main thread, frame end: the ~10 s window */
void vita_sampler_final(void);               /* at exit */
int vita_sampler_on(void);
void vita_cpu_track(const char *name);   /* register the calling thread for the per-thread CPU line */
/* a wait of the main thread under our own mark (restores the guest function after) */
#define VITA_CURFN_PUSH(mark) uint32_t vita_curfn_keep_ = &g_cur_fn ? g_cur_fn : 0u; if (&g_cur_fn) g_cur_fn = (mark)
#define VITA_CURFN_POP() do { if (&g_cur_fn) g_cur_fn = vita_curfn_keep_; } while (0)
#endif
