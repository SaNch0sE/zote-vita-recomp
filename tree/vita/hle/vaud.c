/* vaud.c - see vaud.h. New code for PS2RC-Vita; the clock arithmetic is audio_host_rpc's, the engine binding is
 * hle_audio_psp_init's (lockstep), the split mode follows hle_audio_psp.c's Media Engine path with a thread instead. */
#include <string.h>
#include "vaud.h"

#define LD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define ST(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

/* ------------------------------------------------------------------ 48 kHz blocks -> 44.1 kHz -> output ring */
static void produce48(Vaud *v, const int16_t *s, uint32_t n)
{
    if (v->cfg.tap48) v->cfg.tap48(v->cfg.tap_user, s, n);
    v->produced48 += n;
    int16_t tmp[2 * 64];
    while (n) {                                  /* 64 input frames -> at most 59 output frames */
        uint32_t k = n < 64u ? n : 64u;
        uint32_t m = as_resample48(&v->rs, s, k, tmp);
        if (m) { as_ring_write(&v->ring, tmp, m); v->produced44 += m; }
        s += 2u * k;
        n -= k;
    }
}

static void sink_a(void *user, const int16_t *s, uint32_t n) { produce48((Vaud *)user, s, n); }

/* ------------------------------------------------------------------ Spu2Rec callbacks (game thread, split mode) */
/* the worker made no progress for VAUD_STALL_YIELDS waits: stop feeding it (no more sound) rather than hang the game */
static int stalled(Vaud *v, uint32_t *spins, uint32_t *last_rd)
{
    uint32_t rd = LD(v->cmd_rd);
    if (rd != *last_rd) { *last_rd = rd; *spins = 0; return 0; }
    if (++*spins < VAUD_STALL_YIELDS) return 0;
    v->stalled = 1;
    if (v->cfg.log) v->cfg.log(v->cfg.log_user, 0, "audio: the mix worker stopped consuming commands - sound off\n");
    return 1;
}

static void rec_push(void *u, uint32_t w0, uint32_t w1)
{
    Vaud *v = (Vaud *)u;
    if (v->stalled) return;
    uint32_t wr = v->cmd_wr, spins = 0, last = LD(v->cmd_rd);
    while (wr - LD(v->cmd_rd) >= VAUD_CMDS) {   /* full: the worker is behind - wait for it */
        v->ring_full_waits++;
        if (stalled(v, &spins, &last)) return;
        v->cfg.yield(v->cfg.yield_user);
    }
    uint32_t i = (wr & (VAUD_CMDS - 1u)) * 2u;
    v->cfg.cmd_buf[i] = w0;
    v->cfg.cmd_buf[i + 1] = w1;
    ST(v->cmd_wr, wr + 1u);
}

static void rec_barrier(void *u)
{
    Vaud *v = (Vaud *)u;
    v->barriers++;
    if (v->stalled) return;
    if (vaud_pending(v)) v->barrier_waits++;
    uint32_t spins = 0, last = LD(v->cmd_rd);
    while (vaud_pending(v)) {
        if (stalled(v, &spins, &last)) return;
        v->cfg.yield(v->cfg.yield_user);
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);    /* B's reads of SPU RAM happen before the model's write */
}

/* ------------------------------------------------------------------ set-up */
int vaud_init(Vaud *v, const VaudCfg *cfg)
{
    memset(v, 0, sizeof *v);
    v->cfg = *cfg;
    if (!cfg->spu_ram || !cfg->ring_buf || !cfg->ring_frames || (cfg->ring_frames & (cfg->ring_frames - 1u))) return -1;
    if (cfg->rt) { v->cfg.split = 0; cfg = &v->cfg; if (!cfg->rt_queue || !cfg->yield) return -1; }
    if (cfg->split && (!cfg->cmd_buf || !cfg->yield)) return -1;
    v->a = snd_driver_instance();
    spu2_init(&v->e, cfg->spu_ram);
    v->e.interp = cfg->interp_nearest ? SPU2_INTERP_NEAREST : SPU2_INTERP_LINEAR;
    v->e.mix_limit = (uint32_t)(cfg->voices < 0 ? 0 : cfg->voices);
    SnddConfig sc;
    memset(&sc, 0, sizeof sc);
    sc.io = cfg->io;
    if (cfg->split) {
        spu2_rec_bind(&v->rec, &v->e, &sc.spu, v->a);
        v->rec.push = rec_push;
        v->rec.barrier = rec_barrier;
        v->rec.ram_written = 0;                  /* coherent SMP: nothing to write back */
        v->rec.user = v;
        /* engine B = A as it stands (fresh: before the driver's first register write) - no timer, sink or tap */
        memcpy(&v->b, &v->e, sizeof(Spu2));
        v->b.timer_cb = 0;
        v->b.timer_user = 0;
        v->b.sink = 0;
        v->b.sink_user = 0;
        v->b.tap = 0;
        v->b.x_state_only = 0;
        spu2_rec_set_mode(&v->rec, 1);           /* A state-only from the first command on */
    } else {
        spu2_bind_sndd(&v->e, &sc.spu, v->a, 1);
        v->e.sink = sink_a;
        v->e.sink_user = v;
    }
    sc.alloc = cfg->alloc;
    sc.alloc_user = cfg->alloc_user;
    sc.log = cfg->log;
    sc.log_user = cfg->log_user;
    v->sc = sc;
    if (!cfg->rt) sndd_init(v->a, &v->sc);       /* rt: the IOP thread does it (its coroutines live there) */
    as_ring_init(&v->ring, cfg->ring_buf, cfg->ring_frames);
    int lat = cfg->latency_ms < 40 ? 40 : cfg->latency_ms > 300 ? 300 : cfg->latency_ms;   /* 300: 4x = 1.2 s drop bound < 1.49 s ring */
    int smax = cfg->smax < 1 ? 1 : cfg->smax > 8 ? 8 : cfg->smax;
    int smin = cfg->smin_pct < 75 ? 75 : cfg->smin_pct > 100 ? 100 : cfg->smin_pct;
    as_init(&v->st, &v->ring, cfg->sync, (uint32_t)lat * AS_RATE / 1000u, (uint32_t)smax * AS_ONE);
    v->st.smin = (uint32_t)smin * AS_ONE / 100u;
    /* rt: keep the fill at the stretcher's target + one hop (s stays 1: the stretcher only pulls a LOW fill up) */
    v->rt_target44 = v->st.target + AS_HOP;
    return 0;
}

/* ------------------------------------------------------------------ rt mode (v3) */
static void rep_publish(Vaud *v, const uint8_t *r)          /* IOP thread */
{
    uint32_t s = v->rep_seq;
    ST(v->rep_seq, s + 1u);                                  /* odd: being written */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    memcpy(v->rep, r, SNDD_PACKET_SIZE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    ST(v->rep_seq, s + 2u);
}

static int rep_read(Vaud *v, uint8_t *out, uint32_t n)       /* game thread; 0 = no reply published yet */
{
    for (;;) {
        uint32_t s1 = LD(v->rep_seq);
        if (!s1) return 0;
        if (s1 & 1u) { v->cfg.yield(v->cfg.yield_user); continue; }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        memcpy(out, v->rep, n);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (LD(v->rep_seq) == s1) return 1;
    }
}

/* wait for the IOP thread: 1 = cond became true, 0 = it did not move for VAUD_RT_WAIT_YIELDS waits */
#define RT_WAIT(v, cond) ({ uint32_t _n = 0; while (!(cond) && ++_n < VAUD_RT_WAIT_YIELDS) (v)->cfg.yield((v)->cfg.yield_user); (cond); })

int vaud_rt_rpc(Vaud *v, uint32_t fno, const void *send, uint32_t ssize, void *recv, uint32_t rsize)
{
    v->rpcs++;
    uint8_t *rcv = (uint8_t *)recv;
    if (v->rt_dead) {                                        /* what the driver answers when it is not there */
        if (rcv && rsize) {
            uint32_t n = ssize < rsize ? ssize : rsize;
            if (send && n && rcv != (const uint8_t *)send) memmove(rcv, send, n);
            if (n < rsize) memset(rcv + n, 0, rsize - n);
            if (rsize >= 4 && fno != 1) memset(rcv, 0, 4);
        }
        return 0;
    }
    if (fno == 1 && send && recv && ssize >= SNDD_PACKET_SIZE && rsize >= SNDD_PACKET_SIZE && LD(v->rt_inited)) {
        uint32_t wr = v->q_wr;
        if (wr - LD(v->q_rd) >= VAUD_RTQ) {                 /* full: the IOP thread is behind */
            v->rt_full_waits++;
            if (!RT_WAIT(v, wr - LD(v->q_rd) < VAUD_RTQ)) { v->rt_drops++; goto reply; }   /* never hang the game */
        }
        memcpy(v->cfg.rt_queue + (wr & (VAUD_RTQ - 1u)) * SNDD_PACKET_SIZE, send, SNDD_PACKET_SIZE);
        ST(v->q_wr, wr + 1u);
        if (v->cfg.wake) v->cfg.wake(v->cfg.sig_user);     /* v7: the IOP thread starts on it at once */
        if (wr - LD(v->q_rd) + 1u > v->rt_qmax) v->rt_qmax = wr - LD(v->q_rd) + 1u;
        /* v6: wait until the IOP thread has handled THIS packet, so the reply carries its effect - the game reads the
           reply of the packet it just sent (a key-on must show up as a playing voice at once; with the previous packet's
           reply it saw the new stream voices as stopped and keyed them off again: no music, no cutscene
           props). Only the driver's packet handling is waited for (no rendering); bounded, never hangs the game. */
        if (v->cfg.wait_done && v->cfg.rt_sync_us) {          /* v7: block until signalled (1 ms steps, bounded) */
            uint32_t n = 0, steps = (v->cfg.rt_sync_us + 999u) / 1000u;
            while ((int32_t)(LD(v->q_rd) - (wr + 1u)) < 0 && n < steps) { v->cfg.wait_done(v->cfg.sig_user, 1000u); n++; }
            if ((int32_t)(LD(v->q_rd) - (wr + 1u)) < 0) v->rt_sync_timeouts++;
            v->rt_wait_calls += n;
        } else if (v->cfg.rt_sync_yields) {
            uint32_t n = 0;
            while ((int32_t)(LD(v->q_rd) - (wr + 1u)) < 0 && ++n < v->cfg.rt_sync_yields) v->cfg.yield(v->cfg.yield_user);
            if ((int32_t)(LD(v->q_rd) - (wr + 1u)) < 0) v->rt_sync_timeouts++;
            if (n > v->rt_sync_max) v->rt_sync_max = n;
            v->rt_sync_sum += n;
        }
    reply:
        if (!LD(v->rep_seq)) {                                /* the first packet: wait for its reply */
            v->rt_first_waits++;
            RT_WAIT(v, LD(v->rep_seq) != 0);
        }
        if (!rep_read(v, rcv, SNDD_PACKET_SIZE)) {           /* still none: what the driver answers uninitialised */
            v->rt_stale++;
            if (rcv != (const uint8_t *)send) memmove(rcv, send, SNDD_PACKET_SIZE);
        }
        if (rsize > SNDD_PACKET_SIZE) memset(rcv + SNDD_PACKET_SIZE, 0, rsize - SNDD_PACKET_SIZE);
        return 0;
    }
    /* fno 0, other fnos, fno 1 before init: hand over and wait (blocking on the PS2 as well) */
    uint32_t sn = ssize < SNDD_PACKET_SIZE ? ssize : SNDD_PACKET_SIZE, rn = rsize < SNDD_PACKET_SIZE ? rsize : SNDD_PACKET_SIZE;
    memset(v->req_buf, 0, sizeof v->req_buf);
    if (send && sn) memcpy(v->req_buf, send, sn);
    v->req_fno = fno;
    v->req_ssize = send ? sn : 0;
    v->req_rsize = recv ? rn : 0;
    ST(v->req_state, 1);
    if (v->cfg.wake) v->cfg.wake(v->cfg.sig_user);
    int ok = 0;
    for (int i = 0; i < 6 && !ok; i++) ok = RT_WAIT(v, LD(v->req_state) == 2);   /* <= 30 s: fno 0 loads banks */
    if (!ok) {                                               /* the IOP thread is gone: silent from now on */
        v->rt_dead = 1;
        if (v->cfg.log) v->cfg.log(v->cfg.log_user, 0, "audio: the IOP thread did not answer fno %u in 30 s - silent\n", fno);
        if (rcv && rsize) memset(rcv, 0, rsize);
        return 0;
    }
    if (rcv && rsize) { memset(rcv, 0, rsize); memcpy(rcv, v->req_buf, rn); }
    ST(v->req_state, 0);
    return 0;
}

int vaud_rt_step(Vaud *v)
{
    int did = 0;
    if (!v->drv_inited) { v->drv_inited = 1; sndd_init(v->a, &v->sc); did = 1; }   /* on this thread: coroutines */
    if (LD(v->req_state) == 1) {                             /* a handed-over call */
        uint8_t tmp[SNDD_PACKET_SIZE];
        memcpy(tmp, v->req_buf, sizeof tmp);
        sndd_rpc(v->a, v->req_fno, v->req_ssize ? tmp : NULL, v->req_ssize, v->req_rsize ? v->req_buf : NULL,
                 v->req_rsize, 0);
        if (v->req_fno == 0) ST(v->rt_inited, 1);
        ST(v->req_state, 2);
        if (v->cfg.signal_done) v->cfg.signal_done(v->cfg.sig_user);
        did = 1;
    }
    if (!LD(v->rt_inited)) return did;
    SnddSpu *s = &v->sc.spu;
    static uint8_t rep[SNDD_PACKET_SIZE];
    for (int slice = 0; slice < 64; slice++) {
        uint32_t rd = v->q_rd;                               /* queued packets first, in order */
        while (rd != LD(v->q_wr)) {
            sndd_rpc(v->a, 1, v->cfg.rt_queue + (rd & (VAUD_RTQ - 1u)) * SNDD_PACKET_SIZE, SNDD_PACKET_SIZE, rep,
                     SNDD_PACKET_SIZE, 0);
            rep_publish(v, rep);
            ST(v->q_rd, ++rd);
            if (v->cfg.signal_done) v->cfg.signal_done(v->cfg.sig_user);   /* v7: the waiting game thread runs on */
            v->rt_packets++;
            did = 1;
        }
        /* the stretcher's own fill (written frames ahead of its nominal play position; ring.rd lags that by the
           WSOLA search window, which made the stretcher see too little and slow the music down) */
        uint32_t nom = __atomic_load_n(&v->st.nom, __ATOMIC_ACQUIRE), fill = v->ring.wr - nom;
        if (fill < 0x80000000u && fill >= v->rt_target44) break;   /* enough queued for the DAC */
        for (int k = 0; k < 4; k++) {                        /* up to 256 frames at 48 kHz (5.3 ms), the glue's 64-frame
                                                                lockstep chunks with the IOP serviced in between */
            s->advance(s->user, 64);
            sndd_service(v->a);
            v->rt_frames48 += 64;
            if (v->cfg.wake && LD(v->q_wr) != v->q_rd) break;   /* v7: a packet waits - take it after this chunk */
        }
        did = 1;
    }
    return did;
}

/* ------------------------------------------------------------------ the RPC (game thread) */
int vaud_rpc(Vaud *v, uint32_t fno, const void *send, uint32_t ssize, void *recv, uint32_t rsize, uint64_t now_us)
{
    uint32_t ms = 0;
    if (fno == 1) {                              /* audio_host.c audio_host_rpc, unchanged */
        if (!v->started) { v->started = 1; v->last_us = now_us; }
        uint64_t d = now_us > v->last_us ? now_us - v->last_us : 0;
        if (d > 10000000u) d = 10000000u;
        ms = (uint32_t)(d / 1000u);
        v->last_us += (uint64_t)ms * 1000u;
        if (ms > v->max_ms) v->max_ms = ms;
        if (now_us > v->last_us + 10000000u) v->last_us = now_us;
    }
    v->rpcs++;
    return sndd_rpc(v->a, fno, (const uint8_t *)send, ssize, (uint8_t *)recv, rsize, ms);
}

/* ------------------------------------------------------------------ the worker (split mode) */
uint32_t vaud_work(Vaud *v, uint32_t max)
{
    uint32_t rd = v->cmd_rd, wr = LD(v->cmd_wr), done = 0;
    while (rd != wr && done < max) {
        uint32_t i = (rd & (VAUD_CMDS - 1u)) * 2u;
        uint32_t w0 = v->cfg.cmd_buf[i], w1 = v->cfg.cmd_buf[i + 1];
        uint32_t k = spu2_cmd_apply(&v->b, w0, w1, v->out48);
        if (k) { produce48(v, v->out48, k); v->worker_renders++; }
        rd++;
        done++;
        ST(v->cmd_rd, rd);                       /* consumed: a barrier may proceed once rd == wr */
        if (rd == wr) wr = LD(v->cmd_wr);
    }
    v->worker_cmds += done;
    return done;
}

/* ------------------------------------------------------------------ the feeder */
int vaud_hop(Vaud *v, int16_t *out, uint32_t elapsed) { return as_hop(&v->st, out, elapsed); }

/* ------------------------------------------------------------------ v3: silence for a missing stream pak */
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put_le32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

int vaud_pak_index(const uint8_t *strmpaks, uint32_t bytes, const char *path)
{
    const char *b = path, *s;
    for (s = path; *s; s++) if (*s == '\\' || *s == '/') b = s + 1;
    char want[16];
    uint32_t k = 0;
    for (s = b; *s && *s != '.' && k + 1 < sizeof want; s++) want[k++] = (*s >= 'a' && *s <= 'z') ? (char)(*s - 32) : *s;
    want[k] = 0;
    for (uint32_t i = 0; i + 16u <= bytes; i += 16u) {
        char nm[13];
        memcpy(nm, strmpaks + i, 12);
        nm[12] = 0;
        for (char *c = nm; *c; c++) if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
        if (!strcmp(nm, want)) return (int)(i / 16u);
    }
    return -1;
}

void vaud_synth_stream(const uint8_t *tl, uint32_t tl_bytes, int pak, uint32_t off, uint8_t *dst, uint32_t n)
{
    memset(dst, 0, n);
    if (!tl || pak < 0) return;
    uint8_t h[VAUD_TRACK_HEADER];
    for (uint32_t r = 0; r + 12u <= tl_bytes; r += 12u) {
        if (tl[r] != (uint8_t)pak) continue;
        uint32_t t_off = le32(tl + r + 4), t_size = le32(tl + r + 8);
        if (t_off >= off + n || t_off + VAUD_TRACK_HEADER <= off) continue;   /* header not in [off, off+n) */
        memset(h, 0, sizeof h);
        put_le32(h + 0, 0xFFFFFFFFu);                    /* beat 0 time -1: no beats */
        uint32_t data = t_size > VAUD_TRACK_HEADER ? t_size - VAUD_TRACK_HEADER : 0;
        uint32_t sub = (data / 2u) & ~15u;               /* two ADPCM sub-streams (L, R) */
        for (int k = 0; k < 2; k++) {
            put_le32(h + 0x1F40 + 8 * k, sub);
            h[0x1F44 + 8 * k] = (uint8_t)(24000u & 0xFF);
            h[0x1F45 + 8 * k] = (uint8_t)(24000u >> 8);
        }
        h[0x1F80] = 2;                                   /* i16 number of sub-streams */
        uint32_t a = t_off > off ? t_off : off, e = t_off + VAUD_TRACK_HEADER < off + n ? t_off + VAUD_TRACK_HEADER : off + n;
        memcpy(dst + (a - off), h + (a - t_off), e - a);
    }
}
