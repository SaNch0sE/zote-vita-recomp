/* hle_audio_vita.c - the game's audio on the PS Vita: see hle_audio_vita.h.
 *
 *  game thread                          worker "ps2rc_aud_mix" (core 2)        feeder "ps2rc_aud_out" (core 1)
 *  sound RPC -> vaud_rpc:               vaud_work: commands -> engine B,       vaud_hop: 512 frames from the ring at
 *    driver + state-only engine A,        ADPCM decode + mix, 48 -> 44.1 kHz     real time, WSOLA stretch
 *    commands -> ring (barrier before     -> output ring                      -> sceAudioOutOutput (BGM port,
 *    every SPU RAM write)                                                         44.1 kHz stereo, blocking)
 *  disc reads: synchronous (hle_disc_*, 16 KB stream cache) on the game thread, as the PSP.
 *  split=0: the game thread renders too (A full engine + sink), no worker.
 * Derived from the PS2RC PSP port's engine/sound/psp/hle_audio_psp.c (same project; PROVENANCE.json): options, disc
 * layer + stream cache, statistics; the Media Engine, power and dump parts dropped, the output and threads rewritten
 * for sceAudioOut / SceKernelThread.
 */
#if defined(HLE_VITA) && defined(HLE_HAVE_AUDIO_MODEL)
#include <psp2/audioout.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/cpu.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hle.h"
#include "hle_audio_vita.h"
#include "vaud.h"

#define RING_FRAMES  65536u                      /* 1.49 s at 44.1 kHz (256 KB): loading screens deliver bursts */
#define OUT_BUFS     4
#define CBLOCK       16384u                      /* stream read cache block */
#define MAX_FILES    48

static struct {
    int on, split, voices, vol, sync, latency_ms, smax, smin_pct, interp_nearest, cache_kb, stats_s, out;
    int worker_core, feeder_core, worker_prio, feeder_prio;
    int rt;                                      /* v3: iop=rt (1, default) | lockstep (0) */
    int missing_zero;                            /* v3: missing_streams=zero (1, default) | error (0) */
    int sync_set;                                /* v5: sync given explicitly (else rt -> gap) */
    int rt_sync_ms;                              /* v6: rt_reply=sync: fno 1 waits <= N ms for its own reply (0 = async) */
    int rt_wake_sema;                            /* v7: rt_wake=sema (1, default) | poll (0) */
} opt = {1, 1, 16, 100, AS_STRETCH, 120, 4, 100, 0, 128, 30, 1, 2, 1, 0x10000100 - 10, 0x10000100 - 20, 1, 1, 0, 200, 1};

/* ------------------------------------------------------------------ the disc layer's lock (hle_disc.c DLOCK: weak
   hooks, not defined by the Vita platform before v3). The IOP thread (rt) reads AUDIO files while the game thread
   reads the disc: hle_disc's file table and the platform's descriptor cache must not be used by both at once. */
#include <psp2/kernel/threadmgr/lw_mutex.h>
static SceKernelLwMutexWork disc_mx __attribute__((aligned(8)));
static int disc_mx_ok;
void hle_plat_disc_lock(void) { if (disc_mx_ok) sceKernelLockLwMutex(&disc_mx, 1, NULL); }
void hle_plat_disc_unlock(void) { if (disc_mx_ok) sceKernelUnlockLwMutex(&disc_mx, 1); }

int hle_audio_vita_opt(const char *kv)
{
    const char *eq = strchr(kv, '=');
    if (!eq) return 0;
    char k[32];
    size_t n = (size_t)(eq - kv) < sizeof k - 1 ? (size_t)(eq - kv) : sizeof k - 1;
    memcpy(k, kv, n);
    k[n] = 0;
    const char *v = eq + 1;
    int x = (int)strtol(v, NULL, 0);
    if (!strcmp(k, "audio")) opt.on = x != 0;
    else if (!strcmp(k, "split")) opt.split = x != 0;
    else if (!strcmp(k, "voices")) opt.voices = x < 0 ? 0 : x > 48 ? 48 : x;
    else if (!strcmp(k, "vol")) opt.vol = x < 0 ? 0 : x > 100 ? 100 : x;
    else if (!strcmp(k, "sync")) { opt.sync = !strcmp(v, "gap") ? AS_GAP : !strcmp(v, "pitch") ? AS_PITCH : AS_STRETCH; opt.sync_set = 1; }
    else if (!strcmp(k, "latency_ms")) opt.latency_ms = x < 40 ? 40 : x > 300 ? 300 : x;
    else if (!strcmp(k, "smax")) opt.smax = x < 1 ? 1 : x > 8 ? 8 : x;
    else if (!strcmp(k, "smin_pct")) opt.smin_pct = x < 75 ? 75 : x > 100 ? 100 : x;
    else if (!strcmp(k, "interp")) opt.interp_nearest = !strcmp(v, "nearest");
    else if (!strcmp(k, "cache_kb")) opt.cache_kb = x < 0 ? 0 : x > 512 ? 512 : x;
    else if (!strcmp(k, "stats_s")) opt.stats_s = x < 0 ? 0 : x;
    else if (!strcmp(k, "out")) opt.out = x != 0;
    else if (!strcmp(k, "worker_core")) opt.worker_core = x < 0 ? 0 : x > 2 ? 2 : x;
    else if (!strcmp(k, "feeder_core")) opt.feeder_core = x < 0 ? 0 : x > 2 ? 2 : x;
    else if (!strcmp(k, "worker_prio")) opt.worker_prio = x;
    else if (!strcmp(k, "feeder_prio")) opt.feeder_prio = x;
    else if (!strcmp(k, "iop")) opt.rt = strcmp(v, "lockstep") != 0;
    else if (!strcmp(k, "missing_streams")) opt.missing_zero = strcmp(v, "error") != 0;
    else if (!strcmp(k, "rt_reply")) opt.rt_sync_ms = !strcmp(v, "async") ? 0 : (opt.rt_sync_ms ? opt.rt_sync_ms : 200);
    else if (!strcmp(k, "rt_sync_ms")) opt.rt_sync_ms = x < 0 ? 0 : x > 2000 ? 2000 : x;
    else if (!strcmp(k, "rt_wake")) opt.rt_wake_sema = strcmp(v, "poll") != 0;
    else return 0;
    return 1;
}

/* ------------------------------------------------------------------ state */
typedef struct { char path[48]; int idx; uint32_t size; int zero, pak; SceUID fd; } AFile;   /* zero: missing stream read as silence; fd: v5 own descriptor (rt) */
static const uint8_t *zero_tables(void);
static uint8_t *zt_tl, *zt_sp;
static uint32_t zt_tl_n, zt_sp_n;
typedef struct { int file; uint32_t blk, len, used; uint8_t *data; } CBlk;

static struct {
    void (*log)(void *, int, const char *, ...);
    Vaud *v;
    uint8_t *spu_ram;
    int16_t *ring;
    uint32_t *cmds;
    int16_t *out;                                /* OUT_BUFS x AS_HOP stereo frames */
    CBlk *cache;
    int ncache;
    uint32_t cache_tick;
    AFile files[MAX_FILES];
    int nfiles;
    int split;                                   /* in effect */
    int rt;                                      /* in effect: the IOP side on the worker thread in real time */
    uint8_t *rtq;
    int started;
    uint64_t last_vt_us;
    uint64_t w_rt_packets, w_rt_frames48;
    /* threads */
    SceUID feeder_th, worker_th;
    SceUID sem_work, sem_done;                   /* v7: rt_wake=sema */
    uint64_t w_rpc1_us; uint32_t w_rpc1_max, w_rpc1_n;   /* v7: game-thread fno 1 RPC time per window */
    int port;
    volatile int quit, feeder_running, worker_running, paused;
    volatile uint32_t feed_blocks, feed_busy_us, feed_wait_us, worker_busy_us;
    /* statistics (game thread) */
    uint64_t rpc_us, io_us, rpcs;
    uint32_t io_reads, io_hits, io_misses, io_errors, io_missing;
    uint64_t io_bytes, tables_bytes, io_zero_bytes;
    uint64_t w_t0_us, w_vt0_us, w_rpc_us, w_io_us, w_produced;
    uint32_t w_busy_us, w_worker_us, w_underruns, w_drops, w_hops_sound, w_unity, w_frames, w_barrier_waits;
    uint64_t w_ssum, w_fill;
} A;

static inline uint64_t now_us(void) { return (uint64_t)sceKernelGetProcessTimeWide(); }

static void *tables_alloc(void *user, size_t n)  /* the driver's config tables (fno 0 only) */
{
    (void)user;
    A.tables_bytes += n;
    return calloc(1, n);
}

static void yield_cb(void *user) { (void)user; sceKernelDelayThread(100); }

/* ------------------------------------------------------------------ data: the disc layer (synchronous, as the PSP) */
static AFile *afile(const char *path)
{
    for (int i = 0; i < A.nfiles; i++)
        if (!strcmp(A.files[i].path, path)) return &A.files[i];
    AFile *f = &A.files[A.nfiles < MAX_FILES ? A.nfiles++ : MAX_FILES - 1];
    snprintf(f->path, sizeof f->path, "%s", path);
    f->size = 0;
    f->zero = 0;
    f->fd = -1;
    f->idx = -1;
    if (A.rt && hle_disc_dir) {
        /* v5: the IOP thread reads through its own descriptor - hle_disc's lock is held by the game thread for its
           whole (multi-MB) streaming reads, which stalled the sound for seconds during loads. Same path rule as hle_disc's
           open_entry: <disc dir>/<ISO path> ("AUDIO\SFX\GENRL01.PAK" -> AUDIO/SFX/GENRL01.PAK). */
        char rel[64], full[512];
        size_t k = 0;
        for (const char *s = path; *s && k + 1 < sizeof rel; s++)
            rel[k++] = *s == '\\' ? '/' : (*s >= 'a' && *s <= 'z') ? (char)(*s - 32) : *s;
        rel[k] = 0;
        snprintf(full, sizeof full, "%s/%s", hle_disc_dir, rel);
        SceIoStat st;
        if (sceIoGetstat(full, &st) >= 0 && (f->fd = sceIoOpen(full, SCE_O_RDONLY, 0)) >= 0) {
            f->size = (uint32_t)st.st_size;
            f->idx = 1000 + (int)(f - A.files);          /* a unique key for the stream cache */
            return f;
        }
        f->fd = -1;
    }
    f->idx = hle_disc_open(path, &f->size);      /* "AUDIO\SFX\GENRL01.PAK" -> <disc>/AUDIO/SFX/GENRL01.PAK */
    if (f->idx < 0) {
        uint32_t lsn = 0, sz = 0;
        A.io_missing++;
        /* v3, missing_streams=zero (default): a stream pak the disc has but the Vita folder does not (radio, beats...)
           reads as silence of its real size - with a read error the driver never reports the track ready and the
           game waits for it forever (e.g. track 184, BEATS.PAK) */
        if (opt.missing_zero && !strncmp(path, "AUDIO\\STREAMS\\", 14) && hle_disc_lookup(path, &lsn, &sz) && sz) {
            f->zero = 1;
            f->size = sz;
            zero_tables();
            f->pak = zt_sp ? vaud_pak_index(zt_sp, zt_sp_n, path) : -1;
            LOG("audio: %s not in the disc folder on the Vita - played as %u bytes of silence (missing_streams=zero)\n",
                path, (unsigned)sz);
        } else {
            LOG("audio: %s not in the disc folder on the Vita (deploy the audio files) - the IOP model sees a read "
                "error\n", path);
        }
    }
    return f;
}

static int64_t file_read(AFile *f, uint32_t off, void *dst, uint32_t n)
{
    if (f->fd >= 0) return sceIoPread(f->fd, dst, n, (SceOff)off);   /* v5: own descriptor, no hle_disc lock */
    return hle_disc_read_fd(f->idx, off, dst, n);
}

/* TRAKLKUP.DAT / STRMPAKS.DAT for vaud_synth_stream (loaded at the first missing pak; the AUDIO/CONFIG files are on
   the device, the driver itself needs them) */
static uint8_t *load_whole(const char *path, uint32_t *n_out)
{
    uint32_t sz = 0;
    int idx = hle_disc_open(path, &sz);
    if (idx < 0 || !sz) return NULL;
    uint8_t *p = (uint8_t *)malloc(sz);
    if (p && hle_disc_read_fd(idx, 0, p, sz) != (int64_t)sz) { free(p); return NULL; }
    *n_out = sz;
    return p;
}
static const uint8_t *zero_tables(void)
{
    if (!zt_tl) zt_tl = load_whole("AUDIO\\CONFIG\\TRAKLKUP.DAT", &zt_tl_n);
    if (!zt_sp) zt_sp = load_whole("AUDIO\\CONFIG\\STRMPAKS.DAT", &zt_sp_n);
    return zt_tl;
}

static int io_size(void *user, const char *path, uint32_t *size_out)
{
    (void)user;
    AFile *f = afile(path);
    if (f->zero) { *size_out = f->size; return SNDD_IO_OK; }
    if (f->idx < 0) return SNDD_IO_ERROR;
    *size_out = f->size;
    return SNDD_IO_OK;
}

static int cached_read(AFile *f, uint32_t off, uint8_t *dst, uint32_t n)
{
    while (n) {
        uint32_t blk = off / CBLOCK, in = off % CBLOCK;
        CBlk *c = NULL, *lru = &A.cache[0];
        for (int i = 0; i < A.ncache; i++) {
            if (A.cache[i].len && A.cache[i].file == f->idx && A.cache[i].blk == blk) { c = &A.cache[i]; break; }
            if (A.cache[i].used < lru->used) lru = &A.cache[i];
        }
        if (c) {
            A.io_hits++;
        } else {
            c = lru;
            uint32_t bo = blk * CBLOCK, len = f->size - bo < CBLOCK ? f->size - bo : CBLOCK;
            c->len = 0;
            if (file_read(f, bo, c->data, len) != (int64_t)len) return 0;
            c->file = f->idx;
            c->blk = blk;
            c->len = len;
            A.io_misses++;
            A.io_reads++;
            A.io_bytes += len;
        }
        c->used = ++A.cache_tick;
        uint32_t k = c->len > in ? c->len - in : 0;
        if (k > n) k = n;
        if (!k) return 0;
        memcpy(dst, c->data + in, k);
        dst += k;
        off += k;
        n -= k;
    }
    return 1;
}

static int io_read(void *user, const char *path, uint32_t off, void *dst, uint32_t n)
{
    (void)user;
    AFile *f = afile(path);
    if (f->zero && off <= f->size && n <= f->size - off) {
        vaud_synth_stream(zero_tables(), zt_tl_n, f->pak, off, (uint8_t *)dst, n);   /* silence + track headers */
        A.io_zero_bytes += n;
        return SNDD_IO_OK;
    }
    if (f->idx < 0 || off > f->size || n > f->size - off) { A.io_errors++; return SNDD_IO_ERROR; }
    if (!n) return SNDD_IO_OK;
    uint64_t t0 = now_us();
    int ok;
    if (A.ncache && n < CBLOCK && !strncmp(path, "AUDIO\\STREAMS\\", 14)) {
        ok = cached_read(f, off, dst, n);
    } else {
        ok = file_read(f, off, dst, n) == (int64_t)n;
        A.io_reads++;
        A.io_bytes += n;
    }
    A.io_us += now_us() - t0;
    if (!ok) { A.io_errors++; return SNDD_IO_ERROR; }
    return SNDD_IO_OK;
}

/* ------------------------------------------------------------------ threads */
static int worker(SceSize args, void *argp)
{
    (void)args; (void)argp;
    A.worker_running = 1;
    int idle = 0;
    while (!A.quit) {
        uint32_t t0 = (uint32_t)now_us();
        uint32_t n = A.rt ? (uint32_t)vaud_rt_step(A.v) : vaud_work(A.v, 256);
        if (n) {
            A.worker_busy_us += (uint32_t)now_us() - t0;
            idle = 0;
        } else if (A.rt && A.sem_work >= 0) {
            /* v7: sleep until the game queues something (wake) or 2 ms pass (the ring holds >= the target: time to
               refill before the DAC drains it) */
            SceUInt to = 2000;
            sceKernelWaitSema(A.sem_work, 1, &to);
        } else {
            sceKernelDelayThread(idle++ < 8 ? 200 : 1000);   /* commands arrive once per game frame */
        }
    }
    A.worker_running = 0;
    return 0;
}

/* v7 event hand-off (rt_wake=sema): binary semaphores, a signal on a full one is simply dropped */
static void sig_wake(void *u) { (void)u; sceKernelSignalSema(A.sem_work, 1); }
static void sig_done(void *u) { (void)u; sceKernelSignalSema(A.sem_done, 1); }
static void wait_done(void *u, uint32_t timeout_us)
{
    (void)u;
    SceUInt to = timeout_us;
    sceKernelWaitSema(A.sem_done, 1, &to);
}

static int feeder(SceSize args, void *argp)
{
    (void)args; (void)argp;
    A.feeder_running = 1;
    uint64_t last = now_us(), carry = 0;
    int cur = 0;
    while (!A.quit) {
        if (A.paused) { sceKernelDelayThread(5000); last = now_us(); continue; }
        uint64_t t = now_us();
        uint64_t f = (t - last) * AS_RATE + carry;          /* output frames of real time since the last hop */
        last = t;
        uint32_t elapsed = (uint32_t)(f / 1000000u);
        carry = f % 1000000u;
        int16_t *o = A.out + (uint32_t)cur * AS_HOP * 2u;
        uint32_t t0 = (uint32_t)now_us();
        int snd = vaud_hop(A.v, o, elapsed);
        A.feed_busy_us += (uint32_t)now_us() - t0;
        if (!snd) { sceKernelDelayThread(8000); continue; }  /* prebuffering / starved: the port drains */
        uint32_t t1 = (uint32_t)now_us();
        sceAudioOutOutput(A.port, o);                       /* blocks until the previous hop has started */
        A.feed_wait_us += (uint32_t)now_us() - t1;
        A.feed_blocks++;
        cur = (cur + 1) % OUT_BUFS;
    }
    A.feeder_running = 0;
    return 0;
}

static SceUID start_thread(const char *name, SceKernelThreadEntry fn, int prio, int core, int stack)
{
    static const int masks[3] = {SCE_KERNEL_CPU_MASK_USER_0, SCE_KERNEL_CPU_MASK_USER_1, SCE_KERNEL_CPU_MASK_USER_2};
    SceUID th = sceKernelCreateThread(name, fn, prio, stack, 0, masks[core], NULL);
    if (th < 0) return th;
    int r = sceKernelStartThread(th, 0, NULL);
    if (r < 0) { sceKernelDeleteThread(th); return r; }
    return th;
}

static void set_port_volume(void)
{
    if (A.port < 0) return;
    int vol[2] = {SCE_AUDIO_VOLUME_0DB * opt.vol / 100, SCE_AUDIO_VOLUME_0DB * opt.vol / 100};
    sceAudioOutSetVolume(A.port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);
}

void hle_audio_vita_pause(int on) { A.paused = on != 0; }
void hle_audio_vita_set_volume(int pct)
{
    opt.vol = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    set_port_volume();
}

/* ------------------------------------------------------------------ set-up */
int hle_audio_vita_init(void (*log)(void *user, int level, const char *fmt, ...))
{
    memset(&A, 0, sizeof A);
    A.feeder_th = A.worker_th = -1;
    A.sem_work = A.sem_done = -1;
    A.port = -1;
    A.log = log;
    if (!opt.on) { LOG("audio: off (audio=0) - sound driver silent responder\n"); return 0; }
    uint32_t sz = 0;
    if (hle_disc_open("AUDIO\\CONFIG\\BANKSLOT.DAT", &sz) < 0) {
        LOG("audio: AUDIO/CONFIG/BANKSLOT.DAT not in the disc folder - sound driver silent responder\n");
        return 0;
    }
    A.ncache = opt.cache_kb / (int)(CBLOCK >> 10);
    A.v = (Vaud *)calloc(1, sizeof(Vaud));
    A.spu_ram = (uint8_t *)calloc(1, SPU2_RAM_SIZE);
    A.ring = (int16_t *)calloc(RING_FRAMES, 4);
    A.out = (int16_t *)calloc(OUT_BUFS * AS_HOP, 4);
    A.rt = opt.rt;
    A.cmds = opt.split && !A.rt ? (uint32_t *)calloc(VAUD_CMDS, 8) : NULL;
    A.rtq = A.rt ? (uint8_t *)calloc(VAUD_RTQ, SNDD_PACKET_SIZE) : NULL;
    A.cache = A.ncache ? (CBlk *)calloc((size_t)A.ncache, sizeof(CBlk)) : NULL;
    int ok = A.v && A.spu_ram && A.ring && A.out && (!(opt.split && !A.rt) || A.cmds) && (!A.rt || A.rtq) &&
             (!A.ncache || A.cache);
    for (int i = 0; ok && i < A.ncache; i++) {
        A.cache[i].data = (uint8_t *)malloc(CBLOCK);
        A.cache[i].file = -1;
        if (!A.cache[i].data) ok = 0;
    }
    if (!ok) {
        LOG("audio: out of memory (~%u KB needed) - sound driver silent responder\n",
            (unsigned)((SPU2_RAM_SIZE + RING_FRAMES * 4u + VAUD_CMDS * 8u + sizeof(Vaud)) >> 10) + opt.cache_kb);
        return 0;                                /* (leaks the partial blocks: once, at boot) */
    }
    if (!disc_mx_ok)                             /* before any second thread touches the disc layer */
        disc_mx_ok = sceKernelCreateLwMutex(&disc_mx, "ps2rc_disc", SCE_KERNEL_MUTEX_ATTR_RECURSIVE, 0, NULL) == 0;
    /* the worker first: without it there is no split */
    A.split = opt.split && !A.rt;
    VaudCfg c;
    memset(&c, 0, sizeof c);
    c.split = A.split;
    c.voices = opt.voices;
    c.interp_nearest = opt.interp_nearest;
    c.sync = A.rt && !opt.sync_set ? AS_GAP : opt.sync;   /* v5: rt production follows the DAC - a stretcher would lock in */
    c.latency_ms = opt.latency_ms;
    c.smax = opt.smax;
    c.smin_pct = opt.smin_pct;
    c.spu_ram = A.spu_ram;
    c.ring_buf = A.ring;
    c.ring_frames = RING_FRAMES;
    c.cmd_buf = A.cmds;
    c.io.size = io_size;
    c.io.read = io_read;
    c.alloc = tables_alloc;
    c.log = log;
    c.yield = yield_cb;
    c.rt = A.rt;
    c.rt_queue = A.rtq;
    c.rt_sync_yields = (uint32_t)opt.rt_sync_ms * 10u;      /* yield_cb = 100 us */
    if (A.rt && opt.rt_wake_sema) {             /* v7: event hand-off instead of 0.1-1 ms sleeps on both sides */
        A.sem_work = sceKernelCreateSema("ps2rc_aud_work", 0, 0, 1, NULL);
        A.sem_done = sceKernelCreateSema("ps2rc_aud_done", 0, 0, 1, NULL);
        if (A.sem_work >= 0 && A.sem_done >= 0) {
            c.wake = sig_wake;
            c.wait_done = wait_done;
            c.signal_done = sig_done;
            c.rt_sync_us = (uint32_t)opt.rt_sync_ms * 1000u;
        } else {
            LOG("audio: semaphores failed (%08x %08x) - rt_wake=poll\n", (unsigned)A.sem_work, (unsigned)A.sem_done);
            A.sem_work = A.sem_done = -1;
        }
    }
    if (A.rt) {                                  /* the IOP thread: driver init + everything else runs there */
        if (!disc_mx_ok) {
            LOG("audio: disc lock not created - iop=lockstep\n");
            A.rt = c.rt = 0;
            A.split = c.split = 0;               /* (no command ring was allocated) */
        } else {
            vaud_init(A.v, &c);
            A.worker_th = start_thread("ps2rc_aud_iop", worker, opt.worker_prio, opt.worker_core, 0x10000);
            if (A.worker_th < 0) {
                LOG("audio: IOP thread failed (%08x) - sound driver silent responder\n", (unsigned)A.worker_th);
                return 0;                        /* sndd_init never ran: the silent responder is the safe answer */
            }
        }
    }
    if (!A.rt && A.split) {
        A.worker_th = start_thread("ps2rc_aud_mix", worker, opt.worker_prio, opt.worker_core, 0x10000);
        if (A.worker_th < 0) {
            LOG("audio: worker thread failed (%08x) - split=0, the game thread renders\n", (unsigned)A.worker_th);
            A.split = c.split = 0;
        }
    }
    if (!A.rt) vaud_init(A.v, &c);
    LOG("audio: IOP audio model + SPU2-lite %s; %s; SPU RAM 2048 KB, ring %u KB = %.2f s, "
        "commands %u KB, stream cache %d KB, voices mixed %d\n",
        A.rt ? "in REAL time on its own thread (iop=rt, v3)" : "in lockstep with virtual time",
        A.rt ? "driver + engine on ps2rc_aud_iop, the game thread only queues packets" :
        A.split ? "split: decode + mix on the worker thread" : "everything on the game thread",
        (RING_FRAMES * 4u) >> 10, (double)RING_FRAMES / AS_RATE, A.split ? (VAUD_CMDS * 8u) >> 10 : 0u,
        A.ncache * (int)(CBLOCK >> 10), opt.voices);
    if (opt.out) {
        A.port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, AS_HOP, AS_RATE, SCE_AUDIO_OUT_MODE_STEREO);
        if (A.port < 0) {
            LOG("audio: sceAudioOutOpenPort failed (%08x) - the model runs, nothing is played\n", (unsigned)A.port);
        } else {
            set_port_volume();
            A.feeder_th = start_thread("ps2rc_aud_out", feeder, opt.feeder_prio, opt.feeder_core, 0x8000);
            if (A.feeder_th < 0) {
                LOG("audio: feeder thread failed (%08x) - the model runs, nothing is played\n", (unsigned)A.feeder_th);
                sceAudioOutReleasePort(A.port);
                A.port = -1;
            }
        }
    } else {
        LOG("audio: out=0 - the model runs, nothing is played\n");
    }
    static const char *const sync_names[] = {"stretch", "gap", "pitch"};
    LOG("audio: output %s: BGM port %d, 44.1 kHz, %u-frame hops, volume %d%%, sync %s, latency %d ms, stretch %d%%..%dx, "
        "interp %s; worker core %d prio %#x, feeder core %d prio %#x; stats every %d s\n", A.port >= 0 ? "on" : "OFF",
        A.port, AS_HOP, opt.vol, sync_names[A.rt && !opt.sync_set ? AS_GAP : opt.sync], opt.latency_ms, opt.smin_pct, opt.smax,
        opt.interp_nearest ? "nearest" : "linear", opt.worker_core, (unsigned)opt.worker_prio, opt.feeder_core,
        (unsigned)opt.feeder_prio, opt.stats_s);
    return 1;
}

SndDrv *hle_audio_vita_model(void) { return A.v ? A.v->a : NULL; }

/* ------------------------------------------------------------------ statistics */
static void stats_line(const char *what, uint64_t now, uint64_t vt_us)
{
    Vaud *v = A.v;
    double real_s = (double)(now - A.w_t0_us) / 1e6, virt_s = (double)(vt_us - A.w_vt0_us) / 1e6;
    if (real_s <= 0) real_s = 1e-6;
    const AsStats *s = &v->st.st;
    uint64_t produced = v->produced44;
    uint32_t busy = A.feed_busy_us, wbusy = A.worker_busy_us;
    uint32_t sound = s->hops_sound - A.w_hops_sound, under = s->underruns - A.w_underruns;
    double savg = sound ? (double)(s->s_sum - A.w_ssum) / sound / AS_ONE : 0.0;
    double fill_ms = sound ? (double)(s->fill_sum - A.w_fill) / sound * 1000.0 / AS_RATE : 0.0;
    double model_ms = (double)(A.rpc_us - A.w_rpc_us - (A.rt ? 0 : A.io_us - A.w_io_us)) / 1000.0;   /* rt: io is on the IOP thread */
    LOG("audio %s: %.1f s real / %.1f s virtual: produced %.1f s of sound, played %u hops (%.1f s, %u bit-exact), "
        "underruns %u (%.1f/min), drops %u, stretch avg %.2f, fill avg %.0f ms, %u game frames (largest %u ms); CPU: "
        "%s %.1f ms/s (game thread), worker %.1f ms/s, feeder %.1f ms/s, io %.1f ms/s; barrier waits %u; "
        "ring lost %u frames; peak voices %u; peak sample %d\n", what, real_s, virt_s,
        (double)(produced - A.w_produced) / AS_RATE, sound, sound * (double)AS_HOP / AS_RATE,
        s->hops_unity - A.w_unity, under, under * 60.0 / real_s, s->drops - A.w_drops, savg, fill_ms, A.w_frames,
        v->max_ms, A.rt ? "RPC (queue + own-reply wait)" : "model+engine", model_ms / real_s, (wbusy - A.w_worker_us) / 1000.0 / real_s, (busy - A.w_busy_us) / 1000.0 / real_s,
        (double)(A.io_us - A.w_io_us) / 1000.0 / real_s, (unsigned)(v->barrier_waits - A.w_barrier_waits),
        v->ring.lost, A.split ? v->b.peak_voices : v->e.peak_voices, (int)s->peak);
    if (A.rt)
        LOG("audio rt %s: IOP thread %.1f s of IOP time (real %.1f s), %llu packets (queue max %llu, full waits %llu, "
            "dropped %llu, first-reply waits %llu, stale %llu, own-reply timeouts %llu); game-thread fno1 RPC avg %.3f ms "
            "max %.2f ms over %u calls (%s)\n",
            what, (double)(v->rt_frames48 - A.w_rt_frames48) / 48000.0,
            real_s, (unsigned long long)(v->rt_packets - A.w_rt_packets), (unsigned long long)v->rt_qmax,
            (unsigned long long)v->rt_full_waits, (unsigned long long)v->rt_drops, (unsigned long long)v->rt_first_waits,
            (unsigned long long)v->rt_stale, (unsigned long long)v->rt_sync_timeouts,
            A.w_rpc1_n ? (double)A.w_rpc1_us / 1000.0 / A.w_rpc1_n : 0.0, (double)A.w_rpc1_max / 1000.0, A.w_rpc1_n,
            A.sem_work >= 0 ? "rt_wake=sema" : "rt_wake=poll");
    A.w_rpc1_us = 0;
    A.w_rpc1_max = 0;
    A.w_rpc1_n = 0;
    A.w_rt_packets = v->rt_packets;
    A.w_rt_frames48 = v->rt_frames48;
    A.w_t0_us = now;
    A.w_vt0_us = vt_us;
    A.w_rpc_us = A.rpc_us;
    A.w_io_us = A.io_us;
    A.w_produced = produced;
    A.w_busy_us = busy;
    A.w_worker_us = wbusy;
    A.w_underruns = s->underruns;
    A.w_drops = s->drops;
    A.w_hops_sound = s->hops_sound;
    A.w_unity = s->hops_unity;
    A.w_ssum = s->s_sum;
    A.w_fill = s->fill_sum;
    A.w_barrier_waits = (uint32_t)v->barrier_waits;
    A.w_frames = 0;
    v->max_ms = 0;
}

/* ------------------------------------------------------------------ the RPC (game thread) */
int hle_audio_vita_rpc(uint32_t fno, const void *send, uint32_t ssize, void *recv, uint32_t rsize, uint64_t now_us_v)
{
    if (!A.v) return 0;
    if (fno == 1) {
        if (!A.started) { A.started = 1; A.w_t0_us = now_us(); A.w_vt0_us = now_us_v; }
        A.w_frames++;
    }
    A.last_vt_us = now_us_v;
    uint64_t t0 = now_us();
    if (A.rt) vaud_rt_rpc(A.v, fno, send, ssize, recv, rsize);
    else vaud_rpc(A.v, fno, send, ssize, recv, rsize, now_us_v);
    uint64_t t1 = now_us();
    A.rpc_us += t1 - t0;
    if (fno == 1) { uint32_t d = (uint32_t)(t1 - t0); A.w_rpc1_us += d; A.w_rpc1_n++; if (d > A.w_rpc1_max) A.w_rpc1_max = d; }
    A.rpcs++;
    if (fno == 1 && opt.stats_s && t1 - A.w_t0_us >= (uint64_t)opt.stats_s * 1000000u) stats_line("window", t1, now_us_v);
    return 0;
}

static void join(SceUID *th, volatile int *running)
{
    if (*th < 0) return;
    for (int i = 0; i < 100 && *running; i++) sceKernelDelayThread(5000);
    SceUInt timeout = 500000;
    sceKernelWaitThreadEnd(*th, NULL, &timeout);
    sceKernelDeleteThread(*th);
    *th = -1;
}

int hle_audio_vita_stop(void)
{
    if (!A.v) return 1;
    A.quit = 1;
    join(&A.feeder_th, &A.feeder_running);
    join(&A.worker_th, &A.worker_running);
    if (A.port >= 0 && !A.feeder_running) { sceAudioOutReleasePort(A.port); A.port = -1; }
    return !A.feeder_running && !A.worker_running;
}

void hle_audio_vita_report(void)
{
    if (!A.v) return;
    hle_audio_vita_stop();
    Vaud *v = A.v;
    stats_line("final window", now_us(), A.rt ? A.last_vt_us : v->last_us);
    const AsStats *s = &v->st.st;
    LOG("audio: totals: %llu RPCs, model+engine %.0f ms on the game thread (incl. io %.0f ms), worker %.0f ms, "
        "%.1f s of sound produced; output %u blocks, %u underruns, %u drops (%.1f s cut), stretch %.2f..%.2f, peak "
        "sample %d; io %u reads (%.1f MB; stream cache %u hits / %u misses), %u read errors, %u files missing; config "
        "tables %llu B; split %d: commands %llu, renders %llu, barriers %llu (%llu waited), ring-full waits %llu; ring "
        "lost %u frames; feeder waited %.1f s in sceAudioOutOutput\n", (unsigned long long)A.rpcs, A.rpc_us / 1000.0,
        A.io_us / 1000.0, A.worker_busy_us / 1000.0, (double)v->produced44 / AS_RATE, A.feed_blocks, s->underruns,
        s->drops, (double)s->frames_dropped / AS_RATE, s->s_min == 0xFFFFFFFFu ? 0.0 : (double)s->s_min / AS_ONE,
        (double)s->s_max / AS_ONE, (int)s->peak, A.io_reads, (double)A.io_bytes / 1e6, A.io_hits, A.io_misses,
        A.io_errors, A.io_missing, (unsigned long long)A.tables_bytes, A.split, (unsigned long long)v->worker_cmds,
        (unsigned long long)v->worker_renders, (unsigned long long)v->barriers, (unsigned long long)v->barrier_waits,
        (unsigned long long)v->ring_full_waits, v->ring.lost, A.feed_wait_us / 1e6);
}

#else
typedef int hle_audio_vita_unused;               /* not a Vita audio build */
#endif
