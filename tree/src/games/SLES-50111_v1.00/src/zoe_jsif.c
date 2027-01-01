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
#include "zoe_sound.h"
#include "zoe_movie.h"

enum { CID_JSIFMAN = 0, CID_SOUND = 1, CID_NOTICE = 3, CID_DISC = 4 };
enum { D_STATE = 0, D_RUN = 4, D_SEEK = 12, D_LSN = 16, D_DST = 20, D_DONE = 24, D_LIMIT = 28, D_SIZE = 32, D_RESULT = 36,
       D_CALLBACK = 64 };
#define D_BUSY 0x40000u
#define D_CHUNK 0x8000u

#define SECTOR 2048u
#define DISC_CYCLES_PER_SECTOR (EE_HZ / 2500u)           /* about 5 MB/s, a 4x DVD drive */
#define PHYS(a) ((a) & (HLE_RAM_SIZE - 1))

static uint32_t disc;                                    /* its status block */
static uint32_t game_gp;
static int disc_alarm = -1, disc_stop;
static struct { uint32_t reads, callbacks, stops, late; uint64_t bytes; } stat;
volatile uint32_t zoe_files_read;

HLE_FN(sceSifGetSreg) { RET(ARG(0) == 8 ? 1u << CID_JSIFMAN | 1u << CID_SOUND | 1u << CID_DISC : 0); }

/* ------------------------------------------------------------------ disc */
static uint32_t next_piece(void)
{
    uint32_t limit = gw(disc + D_LIMIT), left = gw(disc + D_SIZE) - gw(disc + D_DONE);
    if (limit - 1u < D_CHUNK) return limit;              /* the piece the game asked for, whatever the size says */
    return left < D_CHUNK ? left : D_CHUNK;
}

/* The platform may have a thread for reading: a piece is read into `data` from the moment it is asked for, and only copied when it is due. Else the game's thread reads
 * it then, and everything stands still for as long as the card takes: 6 to 10 ms on the Vita, and now and then much more */
#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v) __atomic_store_n(&(x), v, __ATOMIC_RELEASE)
static struct { uint32_t state, lsn, sectors, us, us_most, pieces; uint64_t us_all; uint8_t data[D_CHUNK] __attribute__((aligned(64))); } ahead;       /* state: 0 nothing, 1 asked for, 2 there, 3 failed */
void zoe_disc_wake(void) __attribute__((weak));          /* something was asked for: that thread is to call zoe_disc_load() */
void zoe_disc_wait(void) __attribute__((weak));          /* a moment */
int zoe_disc_may_be_late(void) __attribute__((weak));    /* 1: time goes on by itself, so a piece may come later; 0: the same game each time, or its start */
uint64_t zoe_disc_us(void) __attribute__((weak));
int hle_disc_read_lsn_quiet(uint32_t lsn, uint32_t nsect, void *dst);          /* hle_disc.c: for other threads */
void zoe_disc_load(void)
{
    if (LOAD(ahead.state) != 1) return;
    const uint64_t t = zoe_disc_us();
    const int bad = hle_disc_read_lsn_quiet(ahead.lsn, ahead.sectors, ahead.data);
    ahead.us = (uint32_t)(zoe_disc_us() - t);
    ahead.us_all += ahead.us; ahead.pieces++;
    if (ahead.us > ahead.us_most) ahead.us_most = ahead.us;
    STORE(ahead.state, bad ? 3 : 2);
}
static void ask(uint32_t lsn, uint32_t sectors)
{
    while (LOAD(ahead.state) == 1) zoe_disc_wait();
    ahead.lsn = lsn; ahead.sectors = sectors;
    STORE(ahead.state, 1);
    zoe_disc_wake();
}

static void disc_schedule(uint32_t bytes)
{
    if (zoe_disc_wake) ask(gw(disc + D_LSN), (bytes + SECTOR - 1) / SECTOR);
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
    if (zoe_disc_wake) {
        const uint32_t sectors = (n + SECTOR - 1) / SECTOR;
        if (LOAD(ahead.state) == 0 || ahead.lsn != lsn || ahead.sectors != sectors) ask(lsn, sectors);     /* the game changed its mind since */
        if (LOAD(ahead.state) == 1 && zoe_disc_may_be_late()) {
            stat.late++;
            disc_alarm = hle_alarm_add(hle_vtime + EE_HZ / 1000u, HLE_ADDR(jsifNotice), CID_DISC, game_gp, ALARM_TIMER, 0);
            return;
        }
        while (LOAD(ahead.state) == 1) zoe_disc_wait();
        if (ahead.us > 50000) LOG("disc: %u bytes of %s took %u ms, pass %u\n", n, hle_disc_name_of_lsn(lsn), ahead.us / 1000, (unsigned)hle_mainloop_iters);
        if (LOAD(ahead.state) == 3) hle_die(c, "disc: sector %u (%u bytes) is not on the disc", lsn, n);
        STORE(ahead.state, 0);
        memcpy(p, ahead.data, n);
        goto there;
    }
    if (hle_disc_read_lsn(lsn, n / SECTOR, p)) hle_die(c, "disc: sector %u (%u bytes) is not on the disc", lsn, n);
    if (n % SECTOR) {
        uint8_t last[SECTOR];
        if (hle_disc_read_lsn(lsn + n / SECTOR, 1, last)) hle_die(c, "disc: sector %u is not on the disc", lsn + n / SECTOR);
        memcpy(p + n / SECTOR * SECTOR, last, n % SECTOR);
    }
there:
    stat.bytes += n; zoe_files_read += n;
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

/* ------------------------------------------------------------------ sound: src/zoe_sound.c
 * The driver's own status block, 32 bytes: +4 flags, +12 bytes of the stream played per channel, +20 time played, in
 * ticks of 5 ms. The game streams 16 KB blocks of SPU ADPCM and paces movies and cutscenes by these counters. */
static void sound_alarm(void)
{
    hle_alarm_add(hle_vtime + EE_HZ / 200u, HLE_ADDR(jsifNotice), CID_SOUND, game_gp, ALARM_TIMER, 0);
}

static void sound_command(uint32_t fno, uint32_t data, uint32_t size)
{
    static int running;
    VLOG("sound: command %08x\n", fno);
    if (!fno && size < 4) return;                        /* "no music" of a level's script, every pass: no address in it */
    zoe_snd_send(fno, fno ? 0 : gw(data));               /* 0: where the status block is; the others have no data */
    if (running++) return;
    if (zoe_snd_start_platform()) return;
    sound_alarm();
}

/* ------------------------------------------------------------------ the messaging layer */
static void send_cmd(R5900Ctx *c)                        /* (cid, fno, data, size, EE source, IOP destination, bytes) */
{
    uint32_t cid = ARG(0), fno = ARG(1), data = ARG(2), size = ARG(3);
    game_gp = (uint32_t)c->r[28].d[0];
    if (ARG(6)) hle_die(c, "JSIF command %u/%x with a DMA of %u bytes to the IOP", cid, fno, ARG(6));
    if (cid == CID_DISC) disc_command(c, fno, data, size);
    else if (cid == CID_SOUND) sound_command(fno, data, size);
    else hle_die(c, "JSIF command %u/%x (%u bytes)", cid, fno, size);
}
HLE_FN(jsifSendCmd) { send_cmd(c); }
HLE_FN(jsifSendCmdIntr) { send_cmd(c); }

/* The game's handler for notices from the IOP. Nothing sends it notices here; its address is what the alarms above
   call (a3 = the service), so the work of a service runs in interrupt context like the notices did. */
HLE_FN(jsifNotice)
{
    if (ARG(3) == CID_DISC) disc_piece(c);
    else { HLE_FID_SCOPE(7); zoe_snd_step(NULL); sound_alarm(); }
    RET(0);
}

void hle_pack_iop_report(void)
{
    LOG("JSIF: %u disc reads, %llu bytes, %u callbacks, %u stops\n", stat.reads, (unsigned long long)stat.bytes,
        stat.callbacks, stat.stops);
    if (ahead.pieces) LOG("JSIF: %u pieces read by another thread, %u ms, at most %u ms; the game was told to wait %u times\n", ahead.pieces, (unsigned)(ahead.us_all / 1000), ahead.us_most / 1000, stat.late);
    zoe_snd_report();
    zoe_movie_report();
}
