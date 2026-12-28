/* hle_vita_bare.c - the PS Vita platform layer for a pack without a Vita renderer yet: runs the game's logic, draws
 * nothing. For timing and for checking the translation on the real CPU; bare/build.py makes the VPK.
 *
 * Contexts, files, ELF loading and arguments are those of vita/hle/hle_vita.c, without what belongs to the San Andreas
 * pack (screen, controls, sound, sampler). Different here:
 *   - the guest RAM is its own memory block, aligned to 1 MB
 *   - memory card: hle/host/hle_mcfs_host.c, whose clock is virtual time, so a run repeats exactly like on the PC
 *   - asks for 444/222/222/166 MHz (--clock 0 leaves the clocks alone); the log says what it got
 *   - <root>result.txt is written last: the exit code, for a script waiting on the PC
 */
#include <errno.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/rtc.h>
#include <psp2/sysmodule.h>
#include "hle.h"
#include "pace.h"
#include "hle_memcard.h"
#include "hle_prof.h"

#ifndef VITA_ROOT
#error "VITA_ROOT: the data folder with a trailing slash (bare/build.py)"
#endif
#define VITA_STACK_MAIN   (2u << 20)          /* guest thread 1 */
#define VITA_STACK_THREAD (256u << 10)        /* every other guest thread */
#define VITA_MAX_OPEN     24
#define RAM_GUARD         (1u << 20)          /* mapped memory before and after the guest RAM */

int _newlib_heap_size_user = 64 * 1024 * 1024;
unsigned int sceUserMainThreadStackSize = 1024 * 1024;

_Static_assert(offsetof(ucontext_t, vfp) == 40 && offsetof(ucontext_t, fpscr) == 104 &&
               offsetof(ucontext_t, uc_stack) == 112, "vita_ucontext.S layout");

static FILE *logf_;
static uint64_t t0_us;
static const char *disc_usage_path;
static int stuck_seconds = 60, set_clocks = 1;

static void note(const char *file, const char *s, int flags)
{
    char p[128];
    snprintf(p, sizeof p, VITA_ROOT "%s", file);
    SceUID fd = sceIoOpen(p, SCE_O_WRONLY | SCE_O_CREAT | flags, 0666);
    if (fd >= 0) { sceIoWrite(fd, s, strlen(s)); sceIoClose(fd); }
}
static void early_note(const char *s) { note("early.txt", s, SCE_O_APPEND); }   /* before the log is open */

/* ------------------------------------------------------------------ time: paced only with real sound */
int vita_paced;
volatile int vita_hurry;                                 /* the start: no picture and no sound yet, so as fast as it goes */
double hle_host_seconds(void) { return (double)(sceKernelGetProcessTimeWide() - t0_us) / 1e6; }
uint64_t hle_plat_pace_now_us(void) { return sceKernelGetProcessTimeWide() - t0_us; }
void hle_plat_pace_adjust(int64_t us) { (void)us; }
void vita_hurry_wait(void) __attribute__((weak));        /* until all that belongs to it is there, too */
static Pace pace;
int64_t hle_plat_late_us(void)
{
    return vita_paced && !vita_hurry ? pace_late(&pace, (int64_t)hle_plat_pace_now_us(), (int64_t)(hle_vtime * 1000u / (EE_HZ / 1000u))) : 0;
}
void hle_plat_pace(uint64_t vtime)                       /* the game has nothing to do until vtime */
{
    if (!vita_paced) return;
    if (vita_hurry) { pace.running = 0; if (vita_hurry_wait) vita_hurry_wait(); return; }        /* the clock starts with the first picture */
    int64_t wait = pace_wait(&pace, (int64_t)hle_plat_pace_now_us(), (int64_t)(vtime * 1000u / (EE_HZ / 1000u)));
    if (wait) sceKernelDelayThread((SceUInt)(wait > 100000 ? 100000 : wait));
}

/* The fourth core belongs to the system, which leaves most of it free; with the CapUnlocker plugin a game may use it, too. Found out by trying:
 * returns where to put what can go there, core 2 without the plugin (or with --core3 0). */
static int core3 = 1;
static int where_am_i(SceSize n, void *p) { (void)n; (void)p; return sceKernelGetCpuId(); }
int vita_spare_core(void)
{
    static int found;
    if (!found) {
        int on = -1;
        SceUInt timeout = 200000;
        SceUID t = core3 ? sceKernelCreateThread("zoe_core3", where_am_i, 0x10000100 - 16, 0x1000, 0, SCE_KERNEL_CPU_MASK_SYSTEM, NULL) : -1;
        if (t >= 0) {
            if (sceKernelStartThread(t, 0, NULL) >= 0) sceKernelWaitThreadEnd(t, &on, &timeout);
            sceKernelDeleteThread(t);
        }
        found = on == 3 ? SCE_KERNEL_CPU_MASK_SYSTEM : SCE_KERNEL_CPU_MASK_USER_2;
        LOG("vita: the fourth core: %s (%08x)\n", on == 3 ? "used" : core3 ? "not to be had" : "not wanted", (unsigned)(t < 0 ? t : on));
    }
    return found;
}

/* the file table below: the sound's reader thread uses it too */
static SceUID disc_mutex(void)
{
    static SceUID m;
    if (!m) m = sceKernelCreateMutex("disc", SCE_KERNEL_MUTEX_ATTR_RECURSIVE, 0, NULL);     /* first use: at boot, one thread */
    return m;
}
void hle_plat_disc_lock(void) { sceKernelLockMutex(disc_mutex(), 1, NULL); }
void hle_plat_disc_unlock(void) { sceKernelUnlockMutex(disc_mutex(), 1); }

/* ------------------------------------------------------------------ logging */
void hle_plat_log_write(const char *s, size_t n) { if (logf_) fwrite(s, 1, n, logf_); }
void hle_plat_log_flush(void) { if (logf_) fflush(logf_); }
void hle_plat_milestone(const char *line) { (void)line; }
void hle_plat_result_line(const char *line) { (void)line; }
int hle_plat_shot(const char *tag, char *why, unsigned why_n)
{
    (void)tag;
    if (why && why_n) snprintf(why, why_n, "no screen");
    return -1;
}

/* ------------------------------------------------------------------ profiler */
#ifdef HLE_FIDST
/* --sample FROM-TO: which function runs, every 250 us from another core, during these main-loop passes */
static unsigned smp_from, smp_to, smp_n;
static struct { uint32_t id, n; } smp[4096];
#ifdef FID_CHAIN
/* and for whom: the functions that called it, from the marks in a translation whose marks are linked (a tool's, not in this repository) */
typedef struct FidF { uint32_t id; struct FidF *volatile p; } FidF;
FidF *volatile g_cur_fr;
enum { SMP_DEEP = 22, SMP_STACKS = 6000 };
static uint32_t smp_stack[SMP_STACKS][SMP_DEEP + 2];
static unsigned smp_stacks;
static void smp_take(uint32_t id)
{
    if (smp_stacks == SMP_STACKS) return;
    uint32_t *o = smp_stack[smp_stacks++];
    const FidF *f = g_cur_fr;
    o[0] = id;
    for (int n = 1; f && n < SMP_DEEP + 2; n++) {
        const FidF *up = f->p;
        o[n] = f->id;
        if (up <= f || (uintptr_t)up - (uintptr_t)f > 16384) break;      /* the callers' are above */
        f = up;
    }
}
#else
#define smp_take(id) ((void)(id))
#endif
static int sampler_thread(SceSize n, void *p)
{
    (void)n; (void)p;
    for (;;) {
        sceKernelDelayThread(250);
        if (hle_mainloop_iters < smp_from) continue;
        if (hle_mainloop_iters >= smp_to) return 0;
        uint32_t id = g_cur_fn, h = (id * 2654435761u) >> 20;
        smp_take(id);
        for (int k = 0; k < 4096; k++, h = (h + 1) & 4095)
            if (!smp[h].n || smp[h].id == id) { smp[h].id = id; smp[h].n++; smp_n++; break; }
    }
}
static void sampler_start(void)
{
    if (!smp_to) return;
    SceUID t = sceKernelCreateThread("zoe_sampler", sampler_thread, 0x10000100 - 32, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (t >= 0) sceKernelStartThread(t, 0, NULL);
}
static void sampler_report(void)
{
    for (int i = 0; smp_n && i < 4096; i++)
        if (smp[i].n) LOG("SAMPLE %08x %u\n", (unsigned)smp[i].id, (unsigned)smp[i].n);
#ifdef FID_CHAIN
    for (unsigned i = 0; i < smp_stacks; i++) {
        char b[260];
        unsigned at = 0;
        for (int k = 0; k < SMP_DEEP + 2 && (k < 2 || smp_stack[i][k]); k++) at += (unsigned)snprintf(b + at, sizeof b - at, " %x", (unsigned)smp_stack[i][k]);
        LOG("STACK%s\n", b);
    }
#endif
}
#else
static void sampler_start(void) {}
static void sampler_report(void) {}
#endif
int hle_plat_hw_totals(uint64_t tot[20], uint64_t *us) { (void)tot; (void)us; return 0; }
int hle_plat_hw_door(uint32_t raw[20]) { (void)raw; return 0; }
void *hle_plat_prof_alloc(size_t n) { return malloc(n); }
int hle_plat_write_file(const char *name, const void *data, size_t n)
{
    char p[256];
    snprintf(p, sizeof p, VITA_ROOT "%s", name);
    FILE *f = fopen(p, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, n, f);
    return fclose(f) == 0 && w == n ? 0 : -1;
}

/* input: --pad, as on the host; without it the pack's own reading of the Vita's controls, if it has one */
uint16_t hle_live_pad(uint8_t sticks[4]) __attribute__((weak));
static int scripted;
#define MAX_PAD_EV 512
static struct { double t0, t1; uint16_t m; int lx, ly; } pad_ev[MAX_PAD_EV];
static int n_pad_ev;
static void pad_script(const char *s)
{
    scripted = 1;
    while (*s && n_pad_ev < MAX_PAD_EV) {
        double a, b;
        unsigned m, x, y;
        int n = 0;
        if (sscanf(s, "%lf-%lf:%x%n", &a, &b, &m, &n) != 3) break;
        pad_ev[n_pad_ev].t0 = a;
        pad_ev[n_pad_ev].t1 = b;
        pad_ev[n_pad_ev].m = (uint16_t)m;
        pad_ev[n_pad_ev].lx = pad_ev[n_pad_ev].ly = -1;
        s += n;
        if (*s == '@' && sscanf(s, "@%x,%x%n", &x, &y, &n) == 2) {
            pad_ev[n_pad_ev].lx = (int)(x & 0xFF);
            pad_ev[n_pad_ev].ly = (int)(y & 0xFF);
            s += n;
        }
        n_pad_ev++;
        if (*s == ',') s++;
    }
    if (*s) { early_note("--pad: not understood, or too many events: "); early_note(s); sceKernelExitProcess(2); }
}
/* --poke "T:ADDR=BYTE,...", as on the host: one guest byte written once at virtual time T */
#define MAX_POKES 32
static struct { double t; unsigned a, v; int done; } pokes[MAX_POKES];
static int n_pokes;
static void poke_script(const char *s)
{
    int n = 0;
    while (n_pokes < MAX_POKES && sscanf(s, "%lf:%x=%x%n", &pokes[n_pokes].t, &pokes[n_pokes].a, &pokes[n_pokes].v, &n) == 3) {
        n_pokes++;
        s += n;
        if (*s == ',') s++;
    }
    if (*s) { early_note("--poke: not understood, or too many: "); early_note(s); sceKernelExitProcess(2); }
}
static void pokes_apply(double t)
{
    for (int i = 0; i < n_pokes; i++)
        if (!pokes[i].done && t >= pokes[i].t) {
            pokes[i].done = 1;
            LOG("poke (script): guest byte %08x = %02x at vtime %.3f s, frame %llu\n", pokes[i].a, pokes[i].v, t, (unsigned long long)hle_frame);
            sb_(pokes[i].a, (uint8_t)pokes[i].v);
        }
}
uint16_t hle_plat_pad_read(uint8_t sticks[4])
{
    double t = (double)(hle_vtime - hle_pad_shift) / EE_HZ;
    if (n_pokes) pokes_apply(t);
    if (!scripted && hle_live_pad) return hle_live_pad(sticks);
    uint16_t m = 0;
    for (int i = 0; i < n_pad_ev; i++)
        if (t >= pad_ev[i].t0 && t < pad_ev[i].t1) {
            m |= pad_ev[i].m;
            if (pad_ev[i].lx >= 0) { sticks[2] = (uint8_t)pad_ev[i].lx; sticks[3] = (uint8_t)pad_ev[i].ly; }
        }
    static uint16_t last;
    static uint8_t last_lx = 0x80, last_ly = 0x80;
    if (m != last || sticks[2] != last_lx || sticks[3] != last_ly)
        LOG("pad (script): buttons %04x left stick %02x,%02x at vtime %.3f s, frame %llu\n", m, sticks[2], sticks[3],
            t, (unsigned long long)hle_frame);
    last = m;
    last_lx = sticks[2];
    last_ly = sticks[3];
    return m;
}

/* ------------------------------------------------------------------ stacks / coroutines */
static size_t stack_clamp(size_t size)
{
    if (size >= HLE_STACK_MAIN) return VITA_STACK_MAIN;
    if (size > VITA_STACK_THREAD) return VITA_STACK_THREAD;
    return size;
}

#define STACK_PAINT 0xA5u
void *hle_plat_stack_alloc(size_t size)
{
    size = stack_clamp(size);
    void *p = memalign(16, size);
    if (!p) { LOG("FATAL: no memory for a %zu-byte host stack\n", size); hle_exit(4); }
    memset(p, STACK_PAINT, size);                           /* painted: hle_plat_stack_used */
    return p;
}

size_t hle_plat_stack_used(void *stack, size_t size)
{
    size = stack_clamp(size);
    const uint8_t *b = (const uint8_t *)stack;
    size_t i = 0;
    while (i < size && b[i] == STACK_PAINT) i++;
    return size - i;
}

void hle_plat_ctx_make(hle_hostctx *ctx, void *stack, size_t size, void (*fn)(void))
{
    getcontext(ctx);
    ctx->uc_stack.ss_sp = stack;
    ctx->uc_stack.ss_size = stack_clamp(size);
    ctx->uc_link = NULL;
    makecontext(ctx, fn, 0);
}

void hle_plat_ctx_swap(hle_hostctx *save, hle_hostctx *load) { swapcontext(save, load); }

void vita_ucontext_fail(const char *what, int rc)
{
    char b[128];
    snprintf(b, sizeof b, "FATAL: %s failed %08x\n", what, (unsigned)rc);
    early_note(b);
    LOG("%s", b);
    hle_plat_log_flush();
    for (;;) sceKernelExitProcess(6);
}

void vita_ucontext_returned(void)
{
    LOG("FATAL: a host context function returned\n");
    hle_set_exit_reason("host context returned");
    hle_exit(6);
    for (;;) sceKernelExitProcess(6);
}

void *hle_plat_big_alloc(size_t size)
{
    void *p = calloc(1, size);
    if (!p) { LOG("FATAL: out of memory (%zu bytes)\n", size); hle_exit(4); }
    return p;
}

/* ------------------------------------------------------------------ files (read-only; opened on first use) */
#define MAX_FILES 1024
static struct { char *path; SceUID fd; uint64_t last; } files[MAX_FILES];
static int nfiles, nopen;
static uint64_t use_clock;

static SceUID file_fd(int h)
{
    if (files[h].fd >= 0) { files[h].last = ++use_clock; return files[h].fd; }
    if (nopen >= VITA_MAX_OPEN) {                            /* close the least recently used */
        int lru = -1;
        for (int i = 0; i < nfiles; i++)
            if (files[i].fd >= 0 && (lru < 0 || files[i].last < files[lru].last)) lru = i;
        if (lru >= 0) { sceIoClose(files[lru].fd); files[lru].fd = -1; nopen--; }
    }
    SceUID fd = sceIoOpen(files[h].path, SCE_O_RDONLY, 0);
    if (fd < 0) {
        static int warned;
        if (!warned++) LOG("vita io: disc sceIoOpen %s failed %08x (%d of ours open)\n", files[h].path, (unsigned)fd, nopen);
        return fd;
    }
    files[h].fd = fd;
    files[h].last = ++use_clock;
    nopen++;
    return fd;
}

int hle_plat_open(const char *path)
{
    if (nfiles >= MAX_FILES) return -1;
    SceIoStat st;
    if (sceIoGetstat(path, &st) < 0) return -1;              /* the host open() fails for a missing file too */
    files[nfiles].path = strdup(path);
    files[nfiles].fd = -1;
    return nfiles++;
}

int64_t hle_plat_pread(int h, uint64_t off, void *dst, uint32_t n)
{
    if (h < 0 || h >= nfiles) return -1;
    SceUID fd = file_fd(h);
    if (fd < 0) return -1;
    return sceIoPread(fd, dst, n, (SceOff)off);
}

int64_t hle_plat_size(int h)
{
    if (h < 0 || h >= nfiles) return -1;
    SceIoStat st;
    if (sceIoGetstat(files[h].path, &st) < 0) return -1;
    return st.st_size;
}

const char *hle_plat_disc_root(void) { return ""; }

/* timegm (newlib-vita has none; inc/vita_compat.h declares it): UTC broken-down time -> seconds since 1970 */
time_t timegm(struct tm *tm)
{
    static const int cum[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    long y = tm->tm_year + 1900L, m = tm->tm_mon;
    y += m / 12; m %= 12; if (m < 0) { m += 12; y--; }
    long leaps = (y - 1) / 4 - (y - 1) / 100 + (y - 1) / 400 - (1969 / 4 - 1969 / 100 + 1969 / 400);
    long days = (y - 1970) * 365 + leaps + cum[m] + (m > 1 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) +
                tm->tm_mday - 1;
    return (time_t)(((days * 24 + tm->tm_hour) * 60 + tm->tm_min) * 60 + tm->tm_sec);
}

/* ------------------------------------------------------------------ diagnostics */
const char *hle_plat_fn_name(void *pc) { (void)pc; return NULL; }
void hle_plat_backtrace(void) { }
void hle_plat_note_mmio(void *ra, uint32_t a) { (void)ra; (void)a; }
void hle_alias_check(uint32_t a) { (void)a; }

void bare_gfx_early(void) __attribute__((weak));         /* the back end may start before anything is loaded */
void bare_gfx_stop(void) __attribute__((weak));          /* the back end: off the GPU before the process ends */
void hle_plat_exit(int code)
{
    if (bare_gfx_stop) bare_gfx_stop();
    sampler_report();
    hle_disc_usage_dump(disc_usage_path);
    if (logf_) { fflush(logf_); fclose(logf_); logf_ = NULL; }
    char b[32];
    snprintf(b, sizeof b, "exit %d\n", code);
    note("result.txt", b, SCE_O_TRUNC);
    sceKernelExitProcess(code);
    for (;;) sceKernelDelayThread(1000000);
}

/* ends the program when the guest reaches no safe point for --stuck-seconds; keeps the console awake */
static int watchdog_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    uint64_t last = 0;
    double last_change = 0;
    unsigned turns = 0;
    for (;;) {
        sceKernelDelayThread(1000000);
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
        if (++turns % 5 == 0) hle_plat_log_flush();          /* closing the app from outside ends it without the rest of the buffer */
        double now = hle_host_seconds();
        if (hle_progress != last) { last = hle_progress; last_change = now; }
        if (now - last_change < stuck_seconds && now < hle_max_seconds + 30) continue;
        char b[128];
        snprintf(b, sizeof b, "exit 7: %s, last loop at %08x, thread %d\n",
                 now - last_change >= stuck_seconds ? "stuck" : "past the time limit", (unsigned)hle_where,
                 hle_cur ? hle_cur->id : -1);
        note("result.txt", b, SCE_O_TRUNC);
        if (bare_gfx_stop) bare_gfx_stop();
        sceKernelExitProcess(7);                             /* the log keeps what was flushed */
    }
    return 0;
}

static void start_watchdog(void)
{
    SceUID t = sceKernelCreateThread("ps2rc_watchdog", watchdog_thread, 0x10000100, 0x10000, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
    if (t >= 0) sceKernelStartThread(t, 0, NULL);
    else LOG("watchdog thread not created (%08x)\n", (unsigned)t);
}

/* ------------------------------------------------------------------ ELF loading (as the host) */
static int load_elf(const char *path, uint32_t *entry)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t eh[52];
    if (fread(eh, 1, 52, f) != 52 || memcmp(eh, "\x7f" "ELF", 4) != 0) { fclose(f); return 0; }
    uint32_t phoff, e;
    uint16_t phentsize, phnum;
    memcpy(&e, eh + 24, 4);
    memcpy(&phoff, eh + 28, 4);
    memcpy(&phentsize, eh + 42, 2);
    memcpy(&phnum, eh + 44, 2);
    for (int i = 0; i < phnum; i++) {
        uint32_t ph[8];
        fseek(f, phoff + i * phentsize, SEEK_SET);
        if (fread(ph, 4, 8, f) != 8) { fclose(f); return 0; }
        if (ph[0] != 1 || ph[4] == 0) continue;
        if (ph[2] + ph[5] > hle_ram_end) { fclose(f); return 0; }
        fseek(f, ph[1], SEEK_SET);
        if (fread(hle_ram + ph[2], 1, ph[4], f) != ph[4]) { fclose(f); return 0; }
        LOG("loaded segment %08x filesz %x memsz %x\n", ph[2], ph[4], ph[5]);
    }
    fclose(f);
    *entry = e;
    return 1;
}

/* ------------------------------------------------------------------ arguments: <root>args.txt or defaults */
#define MAX_ARGS 128                             /* 64 was nearly full (59 used) */
static char *argv_buf[MAX_ARGS];
extern const char *const bare_play_args[] __attribute__((weak));     /* the pack's settings for playing, up to NULL */
void bare_look_at_data(void) __attribute__((weak));      /* the pack's: does not return if files are missing */
static int playing;
static int load_args(void)
{
    int n = 0;
    argv_buf[n++] = "ps2rc_vita";
    FILE *f = fopen(VITA_ROOT "args.txt", "r");
    if (f) {
        static char line[32768];                       /* a long --pad script */
        while (n < MAX_ARGS - 1 && fgets(line, sizeof line, f)) {
            size_t l = strcspn(line, "\r\n");
            line[l] = 0;
            char *s = line;
            while (*s == ' ' || *s == '\t') s++;
            if (!*s || *s == '#') continue;
            char *sp = strchr(s, ' ');                       /* "--opt value" on one line: two arguments */
            if (sp && s[0] == '-') { *sp = 0; argv_buf[n++] = strdup(s); s = sp + 1; while (*s == ' ') s++; }
            if (*s && n < MAX_ARGS - 1) argv_buf[n++] = strdup(s);
        }
        fclose(f);
        int whole = !bare_play_args;
        for (int i = 1; i < n; i++) whole |= !strcmp(argv_buf[i], "--elf");
        if (whole) return n;
    }
    if (bare_play_args) {                                    /* these first, then those of args.txt: the later one counts */
        int k = 0;
        while (bare_play_args[k]) k++;
        if (n + k > MAX_ARGS) n = MAX_ARGS - k;
        memmove(argv_buf + 1 + k, argv_buf + 1, (size_t)(n - 1) * sizeof argv_buf[0]);
        for (int i = 0; i < k; i++) argv_buf[1 + i] = (char *)bare_play_args[i];
        playing = 1;
        return n + k;
    }
    static const char *def[] = {
        "--elf", VITA_ROOT HLE_PACK_BOOT_ELF, "--disc", VITA_ROOT "disc", "--discmap", VITA_ROOT "discmap.txt",
        "--log", VITA_ROOT "session.log", "--mainloop-limit", "500",
    };
    for (unsigned i = 0; i < sizeof def / sizeof def[0]; i++) argv_buf[n++] = (char *)def[i];
    return n;
}

static uint8_t *alloc_ram(void)
{
    SceKernelAllocMemBlockOpt opt;
    memset(&opt, 0, sizeof opt);
    opt.size = sizeof opt;
    opt.attr = SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT;
    opt.alignment = 1u << 20;
    SceUID uid = sceKernelAllocMemBlock("guest_ram", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, HLE_RAM_SIZE + 2 * RAM_GUARD, &opt);
    void *b = NULL;
    if (uid < 0 || sceKernelGetMemBlockBase(uid, &b) < 0) { LOG("guest RAM block: %08x\n", (unsigned)uid); return NULL; }
    return (uint8_t *)b + RAM_GUARD;                        /* new blocks are zeroed */
}

int main(void)
{
    t0_us = sceKernelGetProcessTimeWide();
    sceIoMkdir(VITA_ROOT, 0777);
    sceIoRemove(VITA_ROOT "early.txt");
    sceIoRemove(VITA_ROOT "result.txt");
    early_note("start\n");
    int argc = load_args();
    char **argv = argv_buf;
    const char *disc = NULL, *discmap = NULL, *logpath = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--elf") && i + 1 < argc) hle_elf_path = argv[++i];
        else if (!strcmp(argv[i], "--disc") && i + 1 < argc) disc = argv[++i];
        else if (!strcmp(argv[i], "--discmap") && i + 1 < argc) discmap = argv[++i];
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) logpath = argv[++i];
        else if (!strcmp(argv[i], "--max-seconds") && i + 1 < argc) hle_max_seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--max-frames") && i + 1 < argc) hle_max_frames = strtoull(argv[++i], 0, 10);
        else if (!strcmp(argv[i], "--mainloop-limit") && i + 1 < argc) hle_opt_mainloop_limit = strtoull(argv[++i], 0, 10);
        else if (!strcmp(argv[i], "--verbose") && i + 1 < argc) hle_verbose = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--stuck-seconds") && i + 1 < argc) stuck_seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--pad") && i + 1 < argc) pad_script(argv[++i]);
        else if (!strcmp(argv[i], "--poke") && i + 1 < argc) poke_script(argv[++i]);
        else if (!strcmp(argv[i], "--memcard") && i + 1 < argc) hle_mc_host_dir = argv[++i];
#ifdef HLE_FIDST
        else if (!strcmp(argv[i], "--sample") && i + 1 < argc) sscanf(argv[++i], "%u-%u", &smp_from, &smp_to);
#endif
        else if (!strcmp(argv[i], "--core3") && i + 1 < argc) core3 = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--clock") && i + 1 < argc) set_clocks = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--disc-usage") && i + 1 < argc) disc_usage_path = argv[++i];
        else if (!strcmp(argv[i], "--prof")) hle_pz_opt_on = 1;
        else if (hle_pack_host_arg && hle_pack_host_arg(argc, argv, &i)) ;
        else { early_note("unknown argument: "); early_note(argv[i]); sceKernelExitProcess(2); }
    }
    if (!hle_elf_path || !disc || !discmap) { early_note("missing --elf/--disc/--discmap\n"); sceKernelExitProcess(2); }
    if (playing) {
        sceIoRemove(VITA_ROOT "log_before.txt");             /* a start after a crash must not take its log away */
        sceIoRename(VITA_ROOT "log.txt", VITA_ROOT "log_before.txt");
        if (hle_mc_host_dir) sceIoMkdir(hle_mc_host_dir, 0777);
    }
    logf_ = fopen(logpath ? logpath : VITA_ROOT "session.log", "w");
    if (!logf_) { early_note("cannot open the log\n"); sceKernelExitProcess(4); }
    setvbuf(logf_, NULL, _IOFBF, 64 << 10);
    int rc = sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_0);
    LOG("vita: game thread on core 0: %08x\n", (unsigned)rc);
    if (set_clocks) {
        scePowerSetArmClockFrequency(set_clocks > 1 ? set_clocks : 444);   /* --clock 333: a test */
        scePowerSetBusClockFrequency(222);
        scePowerSetGpuClockFrequency(222);
        scePowerSetGpuXbarClockFrequency(166);
    }
    LOG("vita: clocks: ARM %d MHz, bus %d MHz, GPU %d MHz, GPU xbar %d MHz\n", scePowerGetArmClockFrequency(),
        scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency());
    /* the R5900's floating point: round toward zero (RMode 11, bits 23:22), flush to zero (bit 24) */
    uint32_t s;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(s));
    s |= (3u << 22) | (1u << 24);
    __asm__ volatile("vmsr fpscr, %0" : : "r"(s));
    if (playing && bare_look_at_data) bare_look_at_data();
    if (bare_gfx_early) bare_gfx_early();
    sampler_start();
    if ((rc = vita_uc_init()) < 0) { LOG("SceFiber: %08x\n", (unsigned)rc); hle_plat_exit(4); }
    hle_ram = alloc_ram();
    if (!hle_ram) { LOG("cannot allocate guest RAM\n"); hle_plat_exit(4); }
    uint32_t entry = 0;
    if (!load_elf(hle_elf_path, &entry)) { LOG("cannot load ELF %s\n", hle_elf_path); hle_plat_exit(4); }
    LOG("PS2RC Vita (no renderer): ELF %s entry %08x, disc %s, guest RAM end %08x at %p, FPSCR %08x\n", hle_elf_path,
        entry, disc, hle_ram_end, (void *)hle_ram, (unsigned)s);
    char mpath[512];
    snprintf(mpath, sizeof mpath, "%s", discmap);
    char *slash = strrchr(mpath, '/');
    snprintf(slash ? slash + 1 : mpath, sizeof mpath - (slash ? (size_t)(slash + 1 - mpath) : 0), "iso_meta.bin");
    if (!hle_disc_init(disc, discmap, mpath)) { LOG("cannot initialise the disc map\n"); hle_plat_exit(4); }
    hle_set_vcallms_mode(hle_opt_vcallms);
    hle_pz_init();
    hle_boot_init(entry);
    hle_plat_log_flush();
    start_watchdog();
    hle_sched_run();
    LOG("scheduler returned\n");
    hle_exit(0);
    return 0;
}

int hle_plat_clock(int t[6])
{
    SceDateTime d;
    SceRtcTick k;
    if (sceRtcGetCurrentClockLocalTime(&d) < 0 || sceRtcGetTick(&d, &k) < 0) return 0;
    k.tick += 9ull * 3600 * 1000000;
    if (sceRtcSetTick(&d, &k) < 0) return 0;
    t[0] = d.year; t[1] = d.month; t[2] = d.day; t[3] = d.hour; t[4] = d.minute; t[5] = d.second;
    return 1;
}
