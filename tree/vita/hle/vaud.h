/* vaud.h - the game's audio pipeline, platform-independent part (PS2RC-Vita).
 *
 * Same model as the PSP port (engine/sound/psp/hle_audio_psp.c): the IOP sound driver (snd_driver.h) + the SPU2-lite
 * engine run in lockstep with the game's VIRTUAL time inside the sound RPC (0x65686580) on the game thread, with
 * audio_host_rpc's clock arithmetic, so every driver reply is the host's. What differs from the PSP:
 *   - no Media Engine: the expensive half of the engine (ADPCM decode, interpolation, mix) can run on another CPU core
 *     through spu2_split.h (split = 1): the game thread keeps the driver + a state-only engine A and records commands
 *     into an SPSC ring; a worker thread (vaud_work) applies them to engine B, renders, resamples and writes the
 *     output ring. Barrier before every SPU RAM write (the platform's coherent SMP needs no cache maintenance);
 *   - split = 0: everything on the game thread (the PSP's audio_me=0 path).
 * The output stage is audio_stretch.h unchanged (48 -> 44.1 kHz, AsRing, WSOLA stretch); a feeder thread calls
 * vaud_hop() at real time and hands the hop to the platform's audio port.
 *
 * Threads: game thread (vaud_rpc), worker (vaud_work, split only), feeder (vaud_hop). The three share only the command
 * ring counters, the output ring counters (one producer: the worker in split mode, the game thread otherwise; one
 * consumer: the feeder) and statistics words. Portable C11 (GCC __atomic builtins), no OS calls: the platform passes
 * a yield callback (used while a barrier or a full command ring waits).
 * New code for PS2RC-Vita (see PROVENANCE.json).
 */
#ifndef VAUD_H
#define VAUD_H

#include <stddef.h>
#include <stdint.h>
#include "snd_driver.h"
#include "spu2_lite.h"
#include "spu2_split.h"
#include "audio_stretch.h"

#define VAUD_CMDS 16384u                        /* command ring entries (two words), a power of two: 128 KB */
#define VAUD_STALL_YIELDS 20000u                /* waits without worker progress before giving up (~2 s at 100 us) */

typedef struct VaudCfg {
    int split;                                  /* 1 = engine B on the worker thread (vaud_work) */
    int voices;                                 /* Spu2.mix_limit (16 = PSP default; 0 = all 48) */
    int interp_nearest;
    int sync;                                   /* AS_STRETCH / AS_GAP / AS_PITCH */
    int latency_ms;                             /* target fill (PSP default 120) */
    int smax;                                   /* largest stretch, x (PSP default 4) */
    int smin_pct;                               /* smallest stretch, percent (PSP default 100) */
    uint8_t *spu_ram;                           /* SPU2_RAM_SIZE bytes, zeroed */
    int16_t *ring_buf;                          /* ring_frames * 2 values */
    uint32_t ring_frames;                       /* a power of two */
    uint32_t *cmd_buf;                          /* VAUD_CMDS * 2 words (split only) */
    SnddIo io;
    void *(*alloc)(void *user, size_t bytes);   /* the driver's config tables (fno 0) */
    void *alloc_user;
    void (*log)(void *user, int level, const char *fmt, ...);
    void *log_user;
    void (*yield)(void *user);                  /* game thread waits (barrier, full ring): sleep/yield a little */
    void *yield_user;
    /* tests only: every 48 kHz block as it is rendered (A's sink, or B on the worker) */
    void (*tap48)(void *user, const int16_t *s, uint32_t n);
    void *tap_user;
    /* v3: rt = 1 - the IOP side runs on its own thread in REAL time (vaud_rt_step), like the PS2's IOP: the game
       thread only queues fno 1 packets (NOWAIT, as the game sends them) and gets the newest reply the driver has
       written; fno 0 / others are handed over and waited for (blocking on the PS2 too). The engine renders when the
       output ring falls below the target fill (the DAC is the clock, no stretch needed), so the music goes on while
       the game thread stalls. Replies are no longer bit-exact with the host lockstep (timing), only with the PS2's
       behaviour. split is ignored (the IOP thread renders everything). */
    int rt;
    uint8_t *rt_queue;                          /* VAUD_RTQ * SNDD_PACKET_SIZE bytes (rt only) */
    uint32_t rt_sync_yields;                    /* v6: fno 1 waits up to this many yields for its own packet's reply
                                                   (0 = v3/v5 behaviour: the newest reply, one or more packets old) */
    /* v7, optional (all NULL = v6 polling): event hand-off instead of sleeping in small steps.
       wake: game thread -> IOP thread, after a packet or a call was queued (e.g. signal a semaphore);
       wait_done: game thread blocks until the IOP thread signals or timeout_us passes (returns either way);
       signal_done: IOP thread -> game thread, after each published reply / answered call. */
    void (*wake)(void *user);
    void (*wait_done)(void *user, uint32_t timeout_us);
    void (*signal_done)(void *user);
    void *sig_user;
    uint32_t rt_sync_us;                        /* v7: bound of the own-reply wait when wait_done is set */
} VaudCfg;

#define VAUD_RTQ 64u                            /* queued fno 1 packets (a power of two): ~2 s at 30 fps of bank loads */
#define VAUD_RT_WAIT_YIELDS 50000u              /* game thread: waits for the IOP thread before giving up (~5 s) */

typedef struct Vaud {
    VaudCfg cfg;
    SndDrv *a;                                  /* the driver (snd_driver_instance()) */
    Spu2 e;                                     /* engine A (game thread) */
    Spu2 b;                                     /* engine B (worker, split only) */
    Spu2Rec rec;
    AsResampler rs;
    AsRing ring;
    AudioStretch st;
    int16_t out48[SPU2_BLOCK_FRAMES * 2];       /* worker's render buffer */
    /* command ring: written by the game thread, read by the worker */
    volatile uint32_t cmd_wr, cmd_rd;
    /* clock (audio_host_rpc) */
    uint64_t last_us;
    int started;
    /* statistics */
    volatile uint64_t produced44;               /* output frames written to the ring (producer) */
    volatile uint64_t produced48;
    uint64_t rpcs, barriers, barrier_waits, ring_full_waits;
    int stalled;                                /* the worker stopped: split commands are dropped (silence) */
    volatile uint64_t worker_cmds, worker_renders;
    uint32_t max_ms;
    /* rt mode */
    volatile uint32_t q_wr, q_rd;               /* fno 1 packet queue (game -> IOP thread) */
    volatile uint32_t rep_seq;                  /* seqlock of rep (odd = being written) */
    uint8_t rep[SNDD_PACKET_SIZE];              /* the newest fno 1 reply */
    volatile int req_state;                     /* 0 idle, 1 posted (game), 2 done (IOP thread) */
    uint32_t req_fno, req_ssize, req_rsize;
    uint8_t req_buf[SNDD_PACKET_SIZE];          /* fno 0 / other: send in, recv out */
    volatile int rt_inited;                     /* fno 0 answered (driver started or not) */
    volatile uint64_t rt_packets, rt_frames48;  /* IOP thread: packets handled, engine frames advanced */
    uint64_t rt_drops, rt_full_waits, rt_first_waits, rt_qmax, rt_stale;
    uint64_t rt_sync_timeouts, rt_sync_max, rt_sync_sum;   /* v6: waits for the own packet's reply (yields) */
    uint64_t rt_wait_calls;                     /* v7: wait_done calls of the own-reply waits */
    uint32_t rt_target44;                       /* output ring fill the IOP thread keeps (frames) */
    SnddConfig sc;                              /* the driver's configuration (rt: sndd_init on the IOP thread) */
    int rt_dead;                                /* a handed-over call was not answered in 30 s: no more calls */
    int drv_inited;
} Vaud;

/* the driver is snd_driver_instance(); cfg is copied. 0 = ok */
int vaud_init(Vaud *v, const VaudCfg *cfg);
/* one SIF RPC to 0x65686580 (game thread); now_us = virtual time in microseconds (as audio_host_rpc) */
int vaud_rpc(Vaud *v, uint32_t fno, const void *send, uint32_t ssize, void *recv, uint32_t rsize, uint64_t now_us);
/* worker (split only): apply up to max commands; returns the number applied (0 = idle) */
uint32_t vaud_work(Vaud *v, uint32_t max);
/* feeder: one hop of AS_HOP 44.1 kHz stereo frames into out; elapsed = output frames of real time since the previous
   call; returns 1 = out holds a block to play, 0 = nothing to play (prebuffering / starved) */
int vaud_hop(Vaud *v, int16_t *out, uint32_t elapsed);
/* rt mode, game thread: the RPC (queues fno 1 / hands over the others; never renders) */
int vaud_rt_rpc(Vaud *v, uint32_t fno, const void *send, uint32_t ssize, void *recv, uint32_t rsize);
/* rt mode, IOP thread: answer a handed-over call, handle queued packets, render until the output ring holds the
   target fill (in slices, packets in between). Returns 1 = did work, 0 = idle (sleep a little) */
int vaud_rt_step(Vaud *v);
/* v3, a stream pak missing on the device: the bytes [off, off+n) of it as silence, with a synthesized track header
   (no beats, 2 sub-streams at 24 kHz - every NTSC v3.00 stream track has that layout - and the sub-stream lengths from
   TRAKLKUP.DAT) wherever a track of this pak starts inside the range, so the driver loads the track, reports it ready
   and plays it to its end in silence instead of failing (otherwise the game waits forever, e.g. for track 184, BEATS.PAK).
   traklkup = TRAKLKUP.DAT (12-byte records: u8 pak, 3 pad, u32 offset, u32 size); pak = index in STRMPAKS.DAT */
#define VAUD_TRACK_HEADER 0x1F84u
void vaud_synth_stream(const uint8_t *traklkup, uint32_t traklkup_bytes, int pak, uint32_t off, uint8_t *dst, uint32_t n);
/* STRMPAKS.DAT (16-byte records, the name in the first 12) index of "AUDIO\\STREAMS\\<NAME>.PAK"; -1 = not found */
int vaud_pak_index(const uint8_t *strmpaks, uint32_t bytes, const char *path);
/* commands still queued for the worker */
static inline uint32_t vaud_pending(const Vaud *v)
{
    return __atomic_load_n(&v->cmd_wr, __ATOMIC_ACQUIRE) - __atomic_load_n(&v->cmd_rd, __ATOMIC_ACQUIRE);
}

#endif
