/* ucontext.h - minimal POSIX ucontext for the PS Vita (Cortex-A9, AAPCS hard-float).
 *
 * newlib-vita has no <ucontext.h>. The PS2RC HLE (hle/core/hle_plat.h, hle/host-style platform, ps2rc/iop/rt
 * iop_rt_ucontext.c) uses only this subset: getcontext before makecontext, makecontext(fn, 0 args), swapcontext.
 * Saved: r4-r11, sp, lr, d8-d15, FPSCR (callee-saved set of AAPCS + the FPU mode). Implementation: vita_ucontext.S.
 * uc_link is not supported: a context whose function returns calls vita_ucontext_returned() (never returns).
 * New file, written for PS2RC-Vita (no third-party code).
 */
#ifndef PS2RC_VITA_UCONTEXT_H
#define PS2RC_VITA_UCONTEXT_H

#include <stddef.h>
#include <stdint.h>

typedef struct ucontext_s {
    uint32_t regs[10];                 /*   0: r4-r11, sp, lr (offsets fixed: vita_ucontext.S) */
    uint64_t vfp[8];                   /*  40: d8-d15 */
    uint32_t fpscr;                    /* 104 */
    uint32_t pad_;
    struct { void *ss_sp; size_t ss_size; int ss_flags; } uc_stack;
    struct ucontext_s *uc_link;        /* must be NULL */
    /* SceFiber backend (vita_ucontext.c; default): NULL fiber = the thread's own context */
    void *fiber;
    void (*fn)(void);
    uint32_t fib_fpscr;
} ucontext_t;

extern int vita_uc_backend;            /* 1 = SceFiber (default), 0 = asm swap (vita_ucontext.S) */
int vita_uc_init(void);                /* loads SCE_SYSMODULE_FIBER; <0 = error */

#ifdef __cplusplus
extern "C" {
#endif
int getcontext(ucontext_t *uc);
void makecontext(ucontext_t *uc, void (*fn)(void), int argc, ...);
int swapcontext(ucontext_t *save, const ucontext_t *load);
void vita_ucontext_returned(void) __attribute__((noreturn));   /* hle_vita.c */
#ifdef __cplusplus
}
#endif

#endif
