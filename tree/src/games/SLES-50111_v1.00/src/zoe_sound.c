/* zoe_sound.c - see zoe_sound.h.
 *
 * IOP_MAIN.IRX is translated to C on the player's computer (pack.toml, [[convert.generators]]) and runs here as it is.
 * What it needs from the modules around it:
 *   jsifman 4 (id, handler, argument): the handler for the game's commands, called with a packet: +12 command, +16 data
 *           9 (EE address, IOP address, bytes): IOP -> EE; the 32 bytes of status, every 5 ms
 *           17 (IOP address, EE address, bytes) -> request, bit 31 of its first word = done; 12 (request): gives it back
 *   cdbios  5, 6: take and free the drive   4 (sector, address, bytes): read, waits for the end
 *   usbfs   the developers' file server; the retail module does nothing
 * Its clock is a hardware timer of 5 ms, which is 240 samples: one step here. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hle.h"
#include "iop_rt.h"
#include "iop_rt_ucontext.h"
#include "spu2_lite.h"
#include "zoe_sound.h"

extern const IopModule zoe_snd_irx;                      /* generated */

#define STEP_US 5000u
#define STEPS_PER_VBLANK 4u                              /* PAL */
#define PENDING 0x80000000u                              /* status +4: the game sets it with every command */
#define DISC_BYTES_PER_US 5u                             /* a 4x DVD drive */
#define PHYS(a) ((a) & (HLE_RAM_SIZE - 1))
#define NQ 256u

volatile int zoe_snd_real_time;
static IopRt *rt;
static Spu2 spu;
static Spu2Reverb reverb[2];
static uint8_t spu_ram[SPU2_RAM_SIZE];
static uint32_t on_command, on_command_arg, on_command_gp, packet, done_word, steps;
static struct { uint32_t fno, data; } q[NQ];
static uint32_t q_in, q_out;                             /* one writer, one reader */
static uint32_t status;                                  /* EE address of the status block */
static int want_real = 1;
static struct { volatile int state; uint32_t lsn, bytes; void *to; } job;   /* 0 none, 1 wanted, 2 done, 3 failed */
static struct { uint32_t sent, lost, loads, bytes, voices, streams, late; } stat;
static struct { uint32_t channels, sent; } stream;       /* the open voice or movie: bytes sent for all channels */
static FILE *wav;
static uint32_t wav_bytes;

#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

/* ------------------------------------------------------------------ what the driver imports */
static void jsif_handler(IopCpu *c)
{
    on_command = iop_arg(c, 1);
    on_command_arg = iop_arg(c, 2);
    on_command_gp = c->r[28];
    iop_ret(c, 0);
}

static void jsif_to_ee(IopCpu *c)
{
    uint32_t to = PHYS(iop_arg(c, 0)), n = iop_arg(c, 2);
    const uint8_t *from = iop_ptr(c, iop_arg(c, 1));
    uint32_t flags;
    if (n != 32) { memcpy(gptr(to, n), from, n); iop_ret(c, 1); return; }
    memcpy(&flags, from + 4, 4);
    if (LOAD(q_in) != q_out) flags |= PENDING;           /* a command came in meanwhile: this status does not know it */
    for (uint32_t i = 0; i < 32; i += 4) {
        uint32_t w;
        memcpy(&w, from + i, 4);
        sw_(to + i, i == 4 ? flags : w);
    }
    if (zoe_snd_real_time) {                             /* one that came in between the look and the write */
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (LOAD(q_in) != q_out) sw_(to + 4, flags | PENDING);
    }
    iop_ret(c, 1);
}

/* A voice of one channel plays from two halves of 2 KB in turn, and the driver counts its data in pieces of 4 KB that begin in the first
 * half. When it has run dry for an odd number of halves, the next block begins in the second one: a piece is then taken for used up after
 * its first half, and 2 KB of the block are never played. In the last block of a voice the driver waits for them for good, and the scene
 * that waits for the voice with it. So a block that comes too late is handed over when the first half is next; the driver asks for the
 * "done" word every 10 ms, in a thread of its own, and goes on with silence. Its variables, two of each, music and voice: */
enum { D_BLOCKS = 0x10AF70, D_ONE_CHANNEL = 0x1F1D8, D_AT = 0x1F1F0, D_NEXT_HALF = 0x1F238, D_HALF_SILENT = 0x1F240, D_DRY = 0x1F258, D_PHASE = 0x1F268 };
static struct { uint8_t *to; uint32_t at, from, n, steps; } held;
static struct { uint32_t blocks, steps; } was_held;

static int out_of_step(const uint8_t *m, uint32_t to)
{
    uint32_t i = (to - D_BLOCKS) >> 15;                  /* two blocks for each */
    if (i > 1) return 0;
#define V(a) IOP_LW(m, (a) + 4 * i)
    return V(D_PHASE) > 2 && V(D_DRY) && V(D_ONE_CHANNEL) && !(V(D_NEXT_HALF) == 0x800 && !V(D_HALF_SILENT) && V(D_AT) < 0x400);
#undef V
}
static void from_ee(uint8_t *m)
{
    memcpy(held.to, gptr(held.from, held.n), held.n);
    held.n = 0;
    IOP_SW(m, done_word, PENDING);
}
static void jsif_from_ee(IopCpu *c)
{
    held.at = iop_arg(c, 0); held.to = iop_ptr(c, held.at); held.from = PHYS(iop_arg(c, 1)); held.n = iop_arg(c, 2); held.steps = 0;
    IOP_SW(c->mem, done_word, 0);
    if (!out_of_step(c->mem, held.at)) from_ee(c->mem);
    else was_held.blocks++;
    iop_ret(c, done_word);
}

static void nothing(IopCpu *c) { iop_ret(c, 0); }

void hle_DelayThread(IopCpu *c);
static void disc_read(IopCpu *c)
{
    uint32_t bytes = iop_arg(c, 2);
    job.lsn = iop_arg(c, 0);
    job.bytes = bytes;
    job.to = iop_ptr(c, iop_arg(c, 1));
    stat.loads++;
    stat.bytes += bytes;
    STORE(job.state, 1);
    if (!zoe_snd_real_time) {
        zoe_snd_load();
        c->r[4] = bytes / DISC_BYTES_PER_US;
        hle_DelayThread(c);
    }
    while (LOAD(job.state) == 1) {                       /* the driver's other threads go on */
        c->r[4] = STEP_US;
        hle_DelayThread(c);
    }
    if (job.state == 3) LOG("sound: sector %u (%u bytes) could not be read\n", job.lsn, job.bytes);
    job.state = 0;
    iop_ret(c, 0);
}

int zoe_snd_loading(void) { return LOAD(job.state) == 1; }
int zoe_snd_load(void)
{
    if (LOAD(job.state) != 1) return 0;
    uint32_t n = job.bytes / 2048u;                      /* the driver asks for whole sectors */
    STORE(job.state, hle_disc_read_lsn(job.lsn, n, job.to) ? 3 : 2);
    return 1;
}

/* ------------------------------------------------------------------ the sound chip */
static void chip_core(void *u, unsigned core, unsigned id, uint32_t value)
{
    if (id == IOP_SD_EFFECT) {
        if (value != 5) LOG("sound: reverb preset %u is not known, \"hall\" is used\n", value);
        spu2_rev_set(&reverb[core], &spu2_rev_hall);
    } else {
        spu2_set_core(u, core, id, value);
    }
}
static void chip_key_on(void *u, unsigned core, uint32_t mask)
{
    stat.voices += (uint32_t)__builtin_popcount(mask);
    spu2_key_on(u, core, mask);
}
static void block_trans(IopCpu *c)                        /* raw PCM through the block channel: no scene uses it so far */
{
    static int said;
    if (iop_arg(c, 1) != 2 && !said++) LOG("sound: a PCM stream was started; not supported\n");
    iop_ret(c, 0);
}

static void driver_log(void *u, int level, const char *fmt, ...)
{
    char b[256];
    va_list ap;
    (void)u;
    if (level > 1) return;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    LOG("sound: %s", b);
}

static void start(void)
{
    IopRtConfig cfg;
    Spu2Ops ops;
    memset(&cfg, 0, sizeof cfg);
    memset(&ops, 0, sizeof ops);
    spu2_init(&spu, spu_ram);
    spu.interp = SPU2_INTERP_GAUSS;
    spu.rev = reverb;
    spu2_bind_ops(&spu, &ops, 0, 0, 0);
    cfg.host_stack = 32 * 1024;
    iop_rt_coro_ucontext(&cfg.coro);
    cfg.sd.user = &spu;
    cfg.sd.ram = spu_ram;
    cfg.sd.ram_size = SPU2_RAM_SIZE;
    cfg.sd.set_param = ops.set_param;
    cfg.sd.set_addr = ops.set_addr;
    cfg.sd.get_envx = ops.get_envx;
    cfg.sd.get_nax = ops.get_nax;
    cfg.sd.key_on = chip_key_on;
    cfg.sd.key_off = ops.key_off;
    cfg.sd.set_irq = ops.set_irq;
    cfg.sd.set_core = chip_core;
    cfg.log = driver_log;
    rt = iop_rt_create(&cfg);
    if (!rt) { LOG("FATAL: no memory for the sound driver\n"); hle_exit(4); }
    static const struct { const char *lib; unsigned num; IopFn fn; } imports[] = {
        {"jsifman", 4, jsif_handler}, {"jsifman", 9, jsif_to_ee}, {"jsifman", 12, nothing}, {"jsifman", 17, jsif_from_ee},
        {"cdbios", 4, disc_read}, {"cdbios", 5, nothing}, {"cdbios", 6, nothing}, {"loadcore", 5, nothing},
        {"usbfs", 5, nothing}, {"usbfs", 6, nothing}, {"usbfs", 7, nothing}, {"usbfs", 9, nothing},
        {"libsd", 18, block_trans},
    };
    for (unsigned i = 0; i < sizeof imports / sizeof *imports; i++) iop_rt_bind(rt, imports[i].lib, imports[i].num, imports[i].fn);
    int r = iop_rt_load(rt, &zoe_snd_irx, 0, 0, 8);
    packet = iop_rt_alloc(rt, 96, 0, 0);
    done_word = packet + 80;
    LOG("sound: driver %s, %s time; start %d, commands %s, timer %llu ns\n", zoe_snd_irx.name,
        zoe_snd_real_time ? "real" : "the game's", r, on_command ? "taken" : "NOT TAKEN", (unsigned long long)iop_rt_timer_period_ns(rt, 0));
}

/* ------------------------------------------------------------------ one step */
void zoe_snd_step(int16_t *out)
{
    if (!rt) start();
    int16_t buf[ZOE_SND_FRAMES * 2];
    while (on_command && LOAD(q_in) != q_out) {
        IOP_SW(iop_rt_mem(rt), packet + 12, q[q_out % NQ].fno);
        IOP_SW(iop_rt_mem(rt), packet + 16, q[q_out % NQ].data);
        STORE(q_out, q_out + 1);
        iop_rt_call_handler(rt, on_command, on_command_gp, packet, on_command_arg, 0);
    }
    if (held.n && (!out_of_step(iop_rt_mem(rt), held.at) || ++held.steps > 100)) from_ee(iop_rt_mem(rt));      /* 100: half a second, more than two halves */
    else if (held.n) was_held.steps++;
    iop_rt_run(rt);
    if (++steps % STEPS_PER_VBLANK == 0) iop_rt_vblank(rt);
    iop_rt_advance_us(rt, STEP_US);
    iop_rt_timer_expire(rt, 0);
    iop_rt_run(rt);
    if (!out && wav) out = buf;
    spu.x_state_only = !out;
    spu2_render48(&spu, out, ZOE_SND_FRAMES);
    if (wav) { fwrite(out, 4, ZOE_SND_FRAMES, wav); wav_bytes += ZOE_SND_FRAMES * 4; }
}

/* ------------------------------------------------------------------ the game's side */
/* The game sends a stream in blocks of 16 KB, the next one while the last one plays. After that one's end is too late: the voice
 * stutters. The game holds blocks back when its frames fall 100 ms behind the voice (vita/bare/pace.h). */
static void stream_command(uint32_t fno)
{
    switch (fno >> 24) {
    case 0xF2: stream.sent = 0; break;
    case 0xF4: stream.channels = fno >> 16 & 255; stat.streams++; break;
    case 0xF3:
        if (stream.sent && status && gw(status + 12) * stream.channels >= stream.sent) {
            stat.late++;
            LOG("sound: block %u of stream %u came too late, pass %llu\n", stream.sent >> 14, stat.streams, (unsigned long long)hle_mainloop_iters);
        }
        stream.sent += 0x4000;
    }
}

void zoe_snd_send(uint32_t fno, uint32_t data)
{
    stream_command(fno);
    if (q_in - LOAD(q_out) >= NQ) { stat.lost++; return; }
    q[q_in % NQ].fno = fno;
    q[q_in % NQ].data = data;
    STORE(q_in, q_in + 1);
    if (!fno) status = PHYS(data);
    else if (zoe_snd_real_time && status) {              /* the driver may have written the block since the game did */
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        __atomic_fetch_or((uint32_t *)gptr(status + 4, 4), PENDING, __ATOMIC_SEQ_CST);
    }
    stat.sent++;
}

/* The game sends a block of a voice, or a movie's, and looks at PENDING until the driver has taken it: up to 5 ms, as on the PS2. In real time the driver is on another
 * core, no event says when it has, and the jump to the next one took until the next VBlank: a picture was lost with every few blocks. */
void zoe_disc_wait(void) __attribute__((weak));          /* a moment */
uint64_t zoe_disc_us(void) __attribute__((weak));
uint64_t hle_pack_wait_other(uint32_t loop)
{
    if (!zoe_snd_real_time || (loop != 0x00437EB8 && loop != 0x00437EE8) || !zoe_disc_wait) return 0;
    const uint64_t t = zoe_disc_us();
    zoe_disc_wait();
    return (zoe_disc_us() - t + 1) * (EE_HZ / 1000000u);
}

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void wav_head(void)
{
    uint8_t h[44] = "RIFF....WAVEfmt \20\0\0\0\1\0\2\0....\0\0\0\0\4\0\20\0data";
    put32(h + 4, wav_bytes + 36);
    put32(h + 24, SPU2_RATE);
    put32(h + 28, SPU2_RATE * 4);
    put32(h + 40, wav_bytes);
    fseek(wav, 0, SEEK_SET);
    fwrite(h, 1, sizeof h, wav);
}

int zoe_snd_start_platform(void)
{
    if (want_real == 2) { if (zoe_snd_platform_load) zoe_snd_platform_load(); return 0; }     /* to compare builds: the game's time, and the other core as busy as with sound */
    return want_real && zoe_snd_platform_start && zoe_snd_platform_start();
}

int zoe_snd_arg(int argc, char **argv, int *i)
{
    if (*i + 1 < argc && !strcmp(argv[*i], "--snd")) { want_real = atoi(argv[++*i]); return 1; }
    if (*i + 1 < argc && !strcmp(argv[*i], "--snd-wav")) {                /* also what is mixed, into a file */
        wav = fopen(argv[++*i], "wb");
        if (wav) wav_head();
        return wav != NULL;
    }
    return 0;
}

void zoe_snd_report(void)
{
    if (rt) LOG("sound: %u commands (%u lost), %u steps, %u disc reads (%u KB), %u notes, at most %u voices\n", stat.sent, stat.lost,
                steps, stat.loads, stat.bytes >> 10, stat.voices, spu.peak_voices);
    if (stat.streams) LOG("sound: %u streams, %u blocks of them too late, %u handed over %u ms later in all\n", stat.streams, stat.late, was_held.blocks, was_held.steps * STEP_US / 1000);
    if (zoe_snd_platform_report) zoe_snd_platform_report();
    if (wav) { wav_head(); fclose(wav); wav = NULL; }
}
