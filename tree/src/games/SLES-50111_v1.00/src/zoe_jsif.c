/* zoe_jsif.c - Konami's IOP messaging layer (JSIFMAN) and the services behind it.
 *
 * The game does not use SIF RPC for its own modules: it sends SIF commands (jsifSendCmd: command id, function number,
 * up to 76 bytes) and polls status blocks in its own memory, which the IOP side overwrites by DMA. Command ids:
 *     0 JSIFMAN (DMA requests)   1 IOP_MAIN (sound)   3 IOP -> EE notices   4 CDBIOS (disc)
 * SIF register 8 holds one bit per command id the IOP side listens to; the game waits for it at boot.
 * Here both sides share the guest RAM, so the status blocks are updated in place.
 *
 * CDBIOS (written from the behaviour of the module on the disc). Status block, 64 bytes + the game's callback:
 *     +0 state: 0 idle, 0x40000 busy (the game sets 0x80000 itself when it sends a command)
 *     +4 running function      +12 seek target          +16 sector       +20 destination    +24 bytes done
 *     +28 bytes until the next callback (outside 1..0x8000: none before the end)            +32 size
 *     +36 results (clock, sector of a file)             +64 callback(block + 16), interrupt context
 *     1 read   2 go on (after a callback)   3 seek   4 stop   5 clock   6 find a file   8 the block's address
 * The callback may change +16..+32: a read goes on as long as "bytes done" is below the size, which is how the game
 * streams through one small buffer.
 */
#include <string.h>
#include "hle.h"

enum { CID_JSIFMAN = 0, CID_SOUND = 1, CID_NOTICE = 3, CID_DISC = 4 };
enum { D_STATE = 0, D_RUN = 4, D_SEEK = 12, D_LSN = 16, D_DST = 20, D_DONE = 24, D_LIMIT = 28, D_SIZE = 32, D_RESULT = 36,
       D_CALLBACK = 64 };
#define D_BUSY 0x40000u
#define D_CHUNK 0x8000u
#define SND_PENDING 0x80000000u

#define SECTOR 2048u
#define DISC_CYCLES_PER_SECTOR (EE_HZ / 2500u)           /* about 5 MB/s, a 4x DVD drive */
#define SOUND_CYCLES (EE_HZ / 1000u)
#define PHYS(a) ((a) & (HLE_RAM_SIZE - 1))

static uint32_t disc, snd;                               /* the status blocks */
static uint32_t game_gp;
static int disc_alarm = -1, disc_stop;
static struct { uint32_t reads, callbacks, stops; uint64_t bytes; } stat;

HLE_FN(sceSifGetSreg) { RET(ARG(0) == 8 ? 1u << CID_JSIFMAN | 1u << CID_SOUND | 1u << CID_DISC : 0); }

/* ------------------------------------------------------------------ disc */
static uint32_t next_piece(void)
{
    uint32_t limit = gw(disc + D_LIMIT), left = gw(disc + D_SIZE) - gw(disc + D_DONE);
    if (limit - 1u < D_CHUNK) return limit;              /* the piece the game asked for, whatever the size says */
    return left < D_CHUNK ? left : D_CHUNK;
}

static void disc_schedule(uint32_t bytes)
{
    uint64_t when = hle_vtime + (uint64_t)(bytes / SECTOR + 1) * DISC_CYCLES_PER_SECTOR;
    disc_alarm = hle_alarm_add(when, HLE_ADDR(jsifNotice), CID_DISC, game_gp, ALARM_TIMER, 0);
}

static void disc_idle(void)
{
    disc_alarm = -1;
    sw_(disc + D_RUN, 0);
    sw_(disc + D_STATE, 0);
}

static void disc_piece(R5900Ctx *c)
{
    uint32_t n = next_piece(), lsn = gw(disc + D_LSN), dst = gw(disc + D_DST), limit = gw(disc + D_LIMIT);
    int by_limit = limit - 1u < D_CHUNK;
    uint8_t *p = gptr(PHYS(dst), n);
    if (hle_disc_read_lsn(lsn, n / SECTOR, p)) hle_die(c, "disc: sector %u (%u bytes) is not on the disc", lsn, n);
    if (n % SECTOR) {
        uint8_t last[SECTOR];
        if (hle_disc_read_lsn(lsn + n / SECTOR, 1, last)) hle_die(c, "disc: sector %u is not on the disc", lsn + n / SECTOR);
        memcpy(p + n / SECTOR * SECTOR, last, n % SECTOR);
    }
    stat.bytes += n;
    if ((int32_t)limit > 0) sw_(disc + D_LIMIT, limit - n);
    sw_(disc + D_LSN, lsn + (n + SECTOR - 1) / SECTOR);
    sw_(disc + D_DST, dst + n);
    sw_(disc + D_DONE, gw(disc + D_DONE) + n);
    if (by_limit || gw(disc + D_DONE) == gw(disc + D_SIZE)) {
        uint32_t cb = gw(disc + D_CALLBACK);
        stat.callbacks++;
        if (cb) hle_call(c, cb, 1, disc + 16);
    }
    if (!disc_stop && (int32_t)gw(disc + D_DONE) < (int32_t)gw(disc + D_SIZE)) disc_schedule(next_piece());
    else disc_idle();
}

static void disc_command(R5900Ctx *c, uint32_t fno, uint32_t data, uint32_t size)
{
    if (fno == 8) {
        disc = PHYS(gw(data));
        disc_idle();
        return;
    }
    if (!disc) hle_die(c, "disc command %u before the status block's address", fno);
    if (fno == 4) {
        stat.stops++;
        disc_stop = 1;                                   /* a read ends at its next piece */
        if (disc_alarm < 0) disc_idle();
        return;
    }
    if (disc_alarm >= 0) {
        if (fno == 1) hle_die(c, "disc: a read was requested during another one");
        LOG("disc: command %u during a read is ignored\n", fno);
        return;
    }
    sw_(disc + D_RUN, fno);
    switch (fno) {
    case 1:
        for (uint32_t o = D_LSN; o <= D_SIZE; o += 4) sw_(disc + o, gw(data + o));
        VLOG("disc: read sector %u (%s) -> %08x, %u bytes, pieces of %d, callback %08x\n", gw(disc + D_LSN),
             hle_disc_name_of_lsn(gw(disc + D_LSN)), gw(disc + D_DST), gw(disc + D_SIZE), (int)gw(disc + D_LIMIT),
             gw(disc + D_CALLBACK));
        stat.reads++;
        disc_stop = 0;
        if ((int32_t)gw(disc + D_DONE) >= (int32_t)gw(disc + D_SIZE)) break;
        sw_(disc + D_STATE, D_BUSY);
        disc_schedule(next_piece());
        return;
    case 3:
        sw_(disc + D_SEEK, gw(data + 16));
        sw_(disc + D_LSN, 0);
        break;
    case 5: {
        static const uint8_t clock[8] = {0, 0, 0, 0x12, 0, 0x01, 0x03, 0x01};    /* BCD: s, m, h, day, month, year */
        gcopy_out(disc + D_RESULT, clock, sizeof clock);
        break;
    }
    case 6: {
        uint32_t lsn, bytes;
        const char *name = gstr(data);
        int ok = hle_disc_lookup(name, &lsn, &bytes);
        LOG("disc: find '%s': %s\n", name, ok ? "found" : "not found");
        sw_(disc + D_RESULT, ok ? lsn : 0xFFFFFFFFu);
        break;
    }
    default:
        hle_die(c, "disc command %u (%u bytes)", fno, size);
    }
    disc_idle();
}

/* ------------------------------------------------------------------ sound: silent, but the streams keep their time
 *
 * Movies and cutscenes are paced by the sound they stream, so the counters of IOP_MAIN's stream player are kept as the
 * module on the disc keeps them. The game sends 16 KB blocks of SPU ADPCM (16 bytes = 28 samples), one after another:
 *     F2 size / 16   F4 channels, sampling rate: opens the stream   F3 address / 16 of a block
 *     FF00000F hold  FF000010 go   FF00000E, FF000011 stop
 * Status block: +4 flags (0x80000000 command pending, set by the game; 0x2000 block being fetched, 0x1000 the same for
 * sound data; 0x10 stream open, nothing buffered yet)   +12 bytes played per channel, in half buffers of 2048
 * +20 time played, in ticks of 5 ms. Both stand still while the stream has run dry. */
enum { S_FLAGS = 4, S_PLAYED = 12, S_TICKS = 20 };
enum { SERVICE_STREAM = 0x100 };                         /* an alarm of our own, not a command id */
#define SND_FETCH 0x3000u
#define SND_FILLING 0x10u
#define STREAM_BLOCK 0x4000u
#define STREAM_HALF 2048u
#define STREAM_TICK (EE_HZ / 200u)

static struct { int open, hold, alarm; uint32_t total, sent, channels, rate, part; } stream = { .alarm = -1 };

static void stream_alarm(void)
{
    stream.alarm = hle_alarm_add(hle_vtime + STREAM_TICK, HLE_ADDR(jsifNotice), SERVICE_STREAM, game_gp, ALARM_TIMER, 0);
}

static void stream_close(void)
{
    if (stream.open) VLOG("sound: stream closed, %u of %u bytes sent, %u ticks\n", stream.sent, stream.total,
                          gw(snd + S_TICKS));
    hle_alarm_cancel(stream.alarm);
    stream.alarm = -1;
    stream.open = 0;
    sw_(snd + S_FLAGS, gw(snd + S_FLAGS) & ~SND_FILLING);
}

static void stream_tick(void)
{
    uint32_t flags = gw(snd + S_FLAGS), played = gw(snd + S_PLAYED);
    if (!stream.open) return;
    if (stream.sent && !(flags & SND_FETCH)) sw_(snd + S_FLAGS, flags &= ~SND_FILLING);
    if (!(flags & SND_FILLING) && !stream.hold && played * stream.channels < stream.sent) {
        sw_(snd + S_TICKS, gw(snd + S_TICKS) + 1);
        stream.part += stream.rate * 16;                 /* in 1 / (28 * 200) bytes */
        if (stream.part >= STREAM_HALF * 28 * 200) {
            stream.part -= STREAM_HALF * 28 * 200;
            sw_(snd + S_PLAYED, played + STREAM_HALF);
        }
    }
    stream_alarm();
}

static void stream_open(R5900Ctx *c, uint32_t format)
{
    stream_close();
    stream.channels = format >> 16;
    stream.rate = format & 0xFFFF;
    if (stream.channels - 1u > 1u || !stream.rate) hle_die(c, "sound: stream format %06x", format);
    stream.sent = stream.part = 0;
    stream.open = 1;
    sw_(snd + S_PLAYED, 0);
    sw_(snd + S_TICKS, 0);
    sw_(snd + S_FLAGS, gw(snd + S_FLAGS) | SND_FILLING);
    VLOG("sound: stream of %u bytes, %u channels, %u Hz\n", stream.total, stream.channels, stream.rate);
    stream_alarm();
}

static void sound_command(R5900Ctx *c, uint32_t fno, uint32_t data)
{
    static int alarm_id = -1;
    if (fno == 0) {
        snd = PHYS(gw(data));
        return;
    }
    VLOG("sound: command %08x\n", fno);
    uint32_t arg = fno & 0xFFFFFFu;
    switch (fno >> 24) {
    case 0xF2: stream.total = arg << 4; break;
    case 0xF3:
        if (stream.open) stream.sent += stream.total - stream.sent < STREAM_BLOCK ? stream.total - stream.sent : STREAM_BLOCK;
        break;
    case 0xF4: stream_open(c, arg); break;
    case 0xFF:
        if (arg == 0x0E || arg == 0x11) stream_close();
        else if (arg == 0x0F || arg == 0x10) stream.hold = arg == 0x0F;
        break;
    }
    hle_alarm_cancel(alarm_id);
    alarm_id = hle_alarm_add(hle_vtime + SOUND_CYCLES, HLE_ADDR(jsifNotice), CID_SOUND, game_gp, ALARM_TIMER, 0);
}

/* ------------------------------------------------------------------ the messaging layer */
static void send_cmd(R5900Ctx *c)                        /* (cid, fno, data, size, EE source, IOP destination, bytes) */
{
    uint32_t cid = ARG(0), fno = ARG(1), data = ARG(2), size = ARG(3);
    game_gp = (uint32_t)c->r[28].d[0];
    if (ARG(6)) hle_die(c, "JSIF command %u/%x with a DMA of %u bytes to the IOP", cid, fno, ARG(6));
    if (cid == CID_DISC) disc_command(c, fno, data, size);
    else if (cid == CID_SOUND) sound_command(c, fno, data);
    else hle_die(c, "JSIF command %u/%x (%u bytes)", cid, fno, size);
}
HLE_FN(jsifSendCmd) { send_cmd(c); }
HLE_FN(jsifSendCmdIntr) { send_cmd(c); }

/* The game's handler for notices from the IOP. Nothing sends it notices here; its address is what the alarms above
   call (a3 = the service), so the work of a service runs in interrupt context like the notices did. */
HLE_FN(jsifNotice)
{
    if (ARG(3) == CID_DISC) disc_piece(c);
    else if (ARG(3) == SERVICE_STREAM) stream_tick();
    else if (snd) sw_(snd + S_FLAGS, gw(snd + S_FLAGS) & ~(SND_PENDING | SND_FETCH));
    RET(0);
}

void hle_pack_iop_report(void)
{
    LOG("JSIF: %u disc reads, %llu bytes, %u callbacks, %u stops\n", stat.reads, (unsigned long long)stat.bytes,
        stat.callbacks, stat.stops);
}
