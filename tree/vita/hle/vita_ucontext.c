/* vita_ucontext.c - the <ucontext.h> API (inc/ucontext.h) for the PS Vita, two backends.
 *   1 (default) SceFiber: makecontext = _sceFiberInitializeImpl on the context's stack; swapcontext = sceFiberRun
 *     (thread -> fiber), sceFiberSwitch (fiber -> fiber) or sceFiberReturnToThread (fiber -> thread). The thread's
 *     own context is any ucontext_t without a fiber (hle_sched.c boot_hc, iop_rt_ucontext.c main_uc: zeroed statics).
 *     FPSCR is saved / restored around every switch (the guest FPU mode RZ + FZ).
 *   0 asm: vita_ucontext.S (attempts 1 and 2 crashed on the device before the first coroutine output).
 * New file, written for PS2RC-Vita. */
#include <malloc.h>
#include <stdint.h>
#include <ucontext.h>
#include <psp2/fiber.h>
#include <psp2/sysmodule.h>

int vita_uc_backend = 1;
/* the running fiber of EACH thread (NULL = the thread itself). the IOP sound driver's coroutines run
   on their own thread (ps2rc_aud_iop) while the game thread switches EE fibers, so one global would mix the two.
   A small table keyed by the thread id; a slot is taken at a thread's first swap and never released (a handful of
   long-lived threads). */
#include <psp2/kernel/threadmgr.h>
void vita_ucontext_fail(const char *what, int rc) __attribute__((noreturn));   /* hle_vita.c */
#define UC_THREADS 8
static struct { volatile SceUID th; SceFiber *cur; } uc_tab[UC_THREADS];
static SceFiber **cur_slot(void)
{
    SceUID me = sceKernelGetThreadId();
    for (int i = 0; i < UC_THREADS; i++)
        if (uc_tab[i].th == me) return &uc_tab[i].cur;
    for (int i = 0; i < UC_THREADS; i++)                  /* claim a free slot (atomic: two threads may race) */
        if (__sync_bool_compare_and_swap(&uc_tab[i].th, 0, me)) { uc_tab[i].cur = NULL; return &uc_tab[i].cur; }
    vita_ucontext_fail("fiber thread table full", UC_THREADS);
}

int vita_asm_getcontext(ucontext_t *uc);
void vita_asm_makecontext(ucontext_t *uc, void (*fn)(void), int argc);
int vita_asm_swapcontext(ucontext_t *save, const ucontext_t *load);
void vita_ucontext_fail(const char *what, int rc) __attribute__((noreturn));   /* hle_vita.c */

static inline uint32_t fpscr_get(void) { uint32_t s; __asm__ volatile("vmrs %0, fpscr" : "=r"(s)); return s; }
static inline void fpscr_set(uint32_t s) { __asm__ volatile("vmsr fpscr, %0" : : "r"(s)); }

int vita_uc_init(void) { return vita_uc_backend ? sceSysmoduleLoadModule(SCE_SYSMODULE_FIBER) : 0; }

int getcontext(ucontext_t *uc)
{
    if (!vita_uc_backend) return vita_asm_getcontext(uc);
    uc->fiber = NULL;
    uc->fib_fpscr = fpscr_get();
    return 0;
}

static void fib_entry(SceUInt32 init, SceUInt32 run)
{
    (void)run;
    ucontext_t *uc = (ucontext_t *)(uintptr_t)init;
    fpscr_set(uc->fib_fpscr);
    uc->fn();
    vita_ucontext_returned();
}

void makecontext(ucontext_t *uc, void (*fn)(void), int argc, ...)
{
    if (!vita_uc_backend) { vita_asm_makecontext(uc, fn, argc); return; }
    SceFiber *f = (SceFiber *)memalign(8, sizeof(SceFiber));
    if (!f) vita_ucontext_fail("fiber object alloc", -1);
    uintptr_t s = (uintptr_t)uc->uc_stack.ss_sp, base = (s + 7u) & ~(uintptr_t)7u;
    SceSize size = (SceSize)((uc->uc_stack.ss_size - (base - s)) & ~(size_t)7u);
    uc->fn = fn;
    uc->fiber = f;
    uc->fib_fpscr = fpscr_get();
    int rc = _sceFiberInitializeImpl(f, "ps2rc_ctx", fib_entry, (SceUInt32)(uintptr_t)uc, (void *)base, size, NULL);
    if (rc < 0) vita_ucontext_fail("sceFiberInitialize", rc);
}

/* save = "where the caller runs now": its fiber is the running one (cur_fiber; NULL = the thread). A context that was
   never made (the scheduler's boot context, the IOP runtime's main context - which runs inside an EE guest fiber)
   thus resumes the fiber it was saved from, not necessarily the thread. */
int swapcontext(ucontext_t *save, const ucontext_t *load)
{
    if (!vita_uc_backend) return vita_asm_swapcontext(save, load);
    SceFiber **slot = cur_slot();
    SceFiber *cur = *slot, *to = (SceFiber *)load->fiber;
    save->fiber = cur;
    save->fib_fpscr = fpscr_get();
    if (to == cur) { fpscr_set(load->fib_fpscr); return 0; }             /* same execution entity */
    *slot = to;
    int rc;
    const char *what;
    if (!to) { what = "sceFiberReturnToThread"; rc = sceFiberReturnToThread(0, NULL); }   /* fiber -> the thread */
    else if (!cur) { what = "sceFiberRun"; rc = sceFiberRun(to, 0, NULL); }               /* thread -> fiber */
    else { what = "sceFiberSwitch"; rc = sceFiberSwitch(to, 0, NULL); }                    /* fiber -> fiber */
    *slot = (SceFiber *)save->fiber;                                      /* resumed here (same thread: a fiber
                                                                             never migrates between threads) */
    if (rc < 0) vita_ucontext_fail(what, rc);
    fpscr_set(save->fib_fpscr);
    return 0;
}
