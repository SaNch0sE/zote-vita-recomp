/* hle_audio_vita.h - the game's audio on the PS Vita (the counterpart of the PSP port's hle_audio_psp.h).
 *
 * The sound RPC server 0x65686580 (hle_iop_servers.c) runs the IOP sound driver + SPU2-lite in lockstep with VIRTUAL
 * time on the game thread (vaud.h: same code and clock as the host, same replies). Output: 48 -> 44.1 kHz, a 1.49 s
 * ring, WSOLA stretch while the game runs slower than real time (audio_stretch.h), a feeder thread that writes 512-frame
 * hops to one sceAudioOut BGM port (44.1 kHz stereo).
 * split=1 (default): ADPCM decode + mix on a worker thread pinned to another core; the game thread keeps the driver and
 * a state-only engine (about 40 % of the engine's work on the PSP measurement).
 *
 * v3, iop=rt (default): the IOP side (driver + engine) runs on its own thread "ps2rc_aud_iop" in REAL
 * time, as the PS2's IOP does: the game thread only queues the per-frame packet (fno 1 is NOWAIT in the game) and gets
 * the newest reply; fno 0 is handed over and waited for. The engine renders when the output ring is below the target,
 * so the music keeps playing while the game thread stalls (multi-second frames). Needs the per-thread fiber table in
 * vita_ucontext.c (per-thread fiber table) and defines hle_plat_disc_lock/unlock (LwMutex) for hle_disc.c.
 * iop=lockstep = v1/v2 behaviour (host-identical replies, game-thread render).
 *
 * Options (hle_audio_vita_opt("key=value"), before init; command line: --audio-opt key=value):
 *   iop=rt|lockstep (rt)
 *   split=0|1 (1)  voices=N (16; 0 = all 48)  vol=0..100 (100)  sync=stretch|gap|pitch  latency_ms=40..300 (120; the stretcher caps the target at ring/4 = 371 ms)
 *   smax=1..8 (4)  smin_pct=75..100 (100)  interp=linear|nearest  cache_kb=N (128: stream read cache)
 *   stats_s=N (30: seconds between statistics lines, 0 = end only)  out=0|1 (0: the model runs, nothing is played)
 *   worker_core=0..2 (2)  feeder_core=0..2 (1)  worker_prio / feeder_prio (Vita priorities, default 0x10000100-10/-20)
 * Fallbacks (logged): no AUDIO/CONFIG/BANKSLOT.DAT in the disc folder, or no memory -> 0 (the caller keeps the silent
 * responder); no audio port or feeder thread -> the driver runs silently (replies unchanged); no worker thread ->
 * split=0.
 */
#ifndef HLE_AUDIO_VITA_H
#define HLE_AUDIO_VITA_H

#include <stdint.h>
#include "snd_driver.h"

/* "key=value"; returns 1 = known key */
int hle_audio_vita_opt(const char *kv);
/* allocates, binds the driver, starts the threads; 1 = ready, 0 = use the silent responder */
int hle_audio_vita_init(void (*log)(void *user, int level, const char *fmt, ...));
/* one SIF RPC to 0x65686580 (fno 0 init, fno 1 frame); now_us = virtual time in microseconds */
int hle_audio_vita_rpc(uint32_t fno, const void *send, uint32_t ssize, void *recv, uint32_t rsize, uint64_t now_us);
SndDrv *hle_audio_vita_model(void);
/* mute (1) while the app is suspended / the system menu is open; 0 = play again */
void hle_audio_vita_pause(int on);
void hle_audio_vita_set_volume(int pct);
/* stop the feeder + worker, release the port (exit paths; idempotent); 1 = stopped */
int hle_audio_vita_stop(void);
/* final statistics (stops first) */
void hle_audio_vita_report(void);

#endif
