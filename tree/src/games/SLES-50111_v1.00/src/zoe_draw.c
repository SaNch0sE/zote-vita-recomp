/* zoe_draw.c - reads the game's display lists and turns every VU1 batch into one draw call.
 *
 * The game has eight blocks of VU1 code, always loaded at the same place, and starts them by address, so the address says
 * what to do with the data; nothing of the VU1 is run. A model: constants to 0..3f, programs 015 and 000 (load them), then per
 * batch an UNPACK of a header (count, state packet, GIF tag) and three quadwords per vertex, and MSCNT, or MSCAL of a
 * preparing program (bones, shapes, reflections) and two MSCNT. The preparing ones are done here at their MSCAL. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif
#include "hle.h"
#include "zoe_movie.h"
#include "zoe_draw.h"
#include "zoe.h"

volatile uint8_t zd_at;
#define GS_MEM zd_gsm
#include "gs_mem.h"
#include "zoe_blocks.h"

uint32_t zd_block_version[16384], zd_uploads;
/* The game sends a sheet, lays others over parts of it, and sends it again in the next frame: a texture's blocks change all the time and
 * are the same whenever it is drawn. So each page of 32 blocks has a sum over its blocks' versions, which comes back with them. */
static uint32_t page_sum[512];
static inline void set_version(uint32_t at, uint32_t v)
{
    uint32_t k = 0x9E3779B1u + 2 * at * 0x85EBCA6Bu;     /* odd */
    page_sum[at / 32] += (v ^ v >> 15) * k - (zd_block_version[at] ^ zd_block_version[at] >> 15) * k;
    zd_block_version[at] = v;
}
uint32_t zd_state_of(ZdBlocks b)
{
    uint32_t v = b.n;
    for (uint32_t i = b.at / 32, e = (b.at + b.n) / 32; i <= e; i++) { v = (v ^ page_sum[i & 511]) * 0x9E3779B1u; v ^= v >> 15; }
    return v;
}
struct ZdStats zd_stats;

/* ------------------------------------------------------------------ GS registers */
static uint64_t gr[256];
static struct { int on; uint32_t x, y, w, h, x0, y0, bp, bw; int psm; uint8_t rest[8]; int nrest; } tx;
static struct { ZdVertF v[3]; int n; ZdVertF cur; uint32_t u, vv, fog; float q; } pv;       /* primitives sent to the GS directly */

/* ---- textures. Every 256-byte block of GS memory carries a number made from what was last written there, not from when:
 * the game sends the same textures again every frame, and the same number means the same contents. */
typedef struct { uint16_t w, h, n, ready; uint16_t to[512]; } Block;      /* place in the block of each unit, line by line */
static Block *layout(int psm)
{
    static Block b32, b16, b16s, b8, b4;
    Block *b;
    switch (psm) {
    case P16: b = &b16; b->w = 16; b->h = 8; break;
    case P16S: b = &b16s; b->w = 16; b->h = 8; break;
    case P8: b = &b8; b->w = 16; b->h = 16; break;
    case P4: b = &b4; b->w = 32; b->h = 16; break;
    default: b = &b32; psm = P32; b->w = 8; b->h = 8;
    }
    if (!b->ready) {
        b->n = (uint16_t)(b->w * b->h);
        for (uint32_t i = 0; i < b->n; i++) b->to[i] = (uint16_t)addr(psm, 0, 2, i % b->w, i / b->w);
        b->ready = 1;
    }
    return b;
}
static inline uint32_t block_at(int psm, const Block *b, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    return addr(psm, bp, bw, x, y) / b->n & 16383;       /* x, y at a block's corner */
}
typedef uint32_t V4 __attribute__((vector_size(16), aligned(4), may_alias));
static uint32_t hash(const void *p, uint32_t n)          /* n: a multiple of 16 */
{
    const V4 *w = p;
    V4 h = {n, 0x9E3779B9u, 0x7F4A7C15u, 0x94D049BBu};
    for (uint32_t i = 0; i < n / 16; i++) {
        if (!(i & 1)) __builtin_prefetch(w + i + 16);    /* the Vita fetches nothing ahead by itself */
        h ^= w[i] * 0xCC9E2D51u; h = (h << 13 | h >> 19) * 5 + 0xE6546B64u;
    }
    uint32_t r = 0;
    for (int k = 0; k < 4; k++) { r = (r ^ h[k]) * 0x85EBCA6Bu; r ^= r >> 15; }
    return r;
}

/* ---- "The same as before?" is asked of every model and texture in every frame, by a hash of all its bytes. Once per frame is enough, and
 * another thread can do it: when a frame starts it goes through what the frame before used, in that order, and is soon ahead
 * of the drawing. The game's thread helps while it waits for the drawing: with this frame's from the end, then with those the next frame
 * will ask for. What nobody has reached is hashed here; the answer is the same. */
/* Reading all of it each time took 1.5 MB a frame while a building falls, out of a cache of 2 MB that all cores share, and all of them waited for the memory. What was
 * the same eight times has its four quarters hashed too (every fourth 64 bytes each), and from then on one quarter is looked at, each time the next. If that is not
 * as it was, all is read as before. Memory that is used for something else is seen at once by any quarter; a change of a few bytes when their turn comes */
typedef struct { uint32_t done, ahead, h, h_ahead; uint8_t same, split; uint32_t part[4]; } Check;     /* done, ahead: frames in which it was hashed, here or by the other
                                                          * thread; split: 1 part is known, 2 too small for it */
typedef struct { const uint8_t *p; uint32_t n; Check c; } Sent;
static struct { uint32_t (*of)(const void *); const void *what; Check *c; } jobs[2][8192];
static uint32_t njobs[2], njobs_out[2];                 /* out: as far as other threads may read them while they are written */
static int recording, preparing;                         /* preparing: for later (zoe_prepare.h). Nothing is drawn, and nothing but what is put back changes */
static volatile uint32_t frame_no = 1;
static volatile int ahead_busy, ahead_stop, helping;
static uint32_t hash_part(const void *p, uint32_t n, uint32_t which, uint32_t start)      /* the 64 bytes at every address whose bits 6 and 7 are `which` */
{
    const uint8_t *b = p, *e = b + n;
    const V4 *w;
    V4 h = {start, 0x9E3779B9u, 0x7F4A7C15u, 0x94D049BBu};
    const uint32_t in = (uint32_t)(uintptr_t)b & 63;
    w = (const V4 *)(const void *)(((uintptr_t)b >> 6 & 3) == which ? b : b - in + ((which - ((uint32_t)(uintptr_t)b >> 6)) & 3) * 64);
    while ((const uint8_t *)w < e) {
        const uint8_t *end = (const uint8_t *)(((uintptr_t)w & ~(uintptr_t)63) + 64), *next = end + 192;
        __builtin_prefetch(next + 256); __builtin_prefetch(next + 288);
        if (end > e) end = e;
        for (; (const uint8_t *)w < end; w++) { h ^= *w * 0xCC9E2D51u; h = (h << 13 | h >> 19) * 5 + 0xE6546B64u; }
        w = (const V4 *)(const void *)next;
    }
    uint32_t r = 0;
    for (int k = 0; k < 4; k++) { r = (r ^ h[k]) * 0x85EBCA6Bu; r ^= r >> 15; }
    return r;
}
static uint32_t sent_hash(const void *s) { return hash(((const Sent *)s)->p, ((const Sent *)s)->n); }
static void job(uint32_t f, Check *c, uint32_t (*of)(const void *), const void *what)      /* for the next frame */
{
    uint32_t k = f & 1;
    if (!recording) __atomic_store_n(&njobs_out[k], njobs[k], __ATOMIC_RELEASE);    /* not this one: a model that has changed is made anew after this */
    if (njobs[k] < 8192) { jobs[k][njobs[k]].of = of; jobs[k][njobs[k]].what = what; jobs[k][njobs[k]++].c = c; }
}
static uint32_t contents(const void *what);
static int due(const void *model, uint32_t f);
static uint32_t part_of(uint32_t (*of)(const void *), const void *what, uint32_t which);
static uint32_t size_of(uint32_t (*of)(const void *), const void *what);
static uint32_t turn(uint32_t (*of)(const void *), const void *what, uint32_t f);
static int quarters = 1;
static uint32_t look(const Check *c, uint32_t (*of)(const void *), const void *what, uint32_t f)      /* by any thread; c->h if it is the same */
{
    if (c->split == 1) { const uint32_t k = turn(of, what, f); if (part_of(of, what, k) == c->part[k]) return c->h; }
    return of(what);
}
static void settled(Check *c, uint32_t (*of)(const void *), const void *what, uint32_t h)      /* before c->h becomes h */
{
    static uint32_t f, bytes;                            /* read for this in one frame: not all at once */
    if (h != c->h) { c->same = c->split = 0; return; }
    if (c->split || !quarters || ++c->same < 8) return;
    c->same = 7;
    if (f != frame_no) { f = frame_no; bytes = 0; }
    if (bytes >= 32768) return;
    const uint32_t n = size_of(of, what);
    if (n < (of == sent_hash ? 4096u : 1024u)) { c->split = 2; return; }      /* palettes change by a few colours, often: 985 times in 1.8 million looks at a quarter one was missed, nothing else */
    bytes += n;
    for (uint32_t k = 0; k < 4; k++) c->part[k] = part_of(of, what, k);
    if (of(what) == h) __atomic_store_n(&c->split, 1, __ATOMIC_RELEASE);
}
static uint32_t check(Check *c, uint32_t (*of)(const void *), const void *what)
{
    uint32_t f = frame_no, h;
    if (c->done == f) return c->h;
    job(f, c, of, what);
    uint8_t was = zd_at;
    zd_at = ZD_AT_HASH;
    if (c->ahead == f) { __sync_synchronize(); h = c->h_ahead; zd_stats.ahead++; }
    else { c->done = f; h = look(c, of, what, f); zd_stats.self++; }
    settled(c, of, what, h);
    zd_at = was;
    c->h = h;
    c->done = f;
    return c->h;
}
static void check_one(uint32_t k, uint32_t i, uint32_t f)
{
    Check *c = jobs[k][i].c;
    if (c->done == f || c->ahead == f) return;           /* the drawing was faster; or it was a big one */
    if (jobs[k][i].of == contents && !due(jobs[k][i].what, f)) return;
    c->h_ahead = look(c, jobs[k][i].of, jobs[k][i].what, f);
    __sync_synchronize();
    c->ahead = f;
}
void zd_check_ahead(void)
{
    uint32_t f = frame_no, k = ~f & 1, n = njobs[k];
    for (uint32_t i = 0; i < n && !ahead_stop; i++)      /* the few big sheets first: half of the work, and the drawing comes to them some ms later */
        if (jobs[k][i].of == sent_hash && ((const Sent *)jobs[k][i].what)->n >= 16384) check_one(k, i, f);
    for (uint32_t i = n / 8; i < n && !ahead_stop; i++) {                    /* the drawing has started too: side by side both would do the same ones */
        uint32_t at = __atomic_load_n(&njobs[f & 1], __ATOMIC_RELAXED) + 4;                         /* it is nearly here: on, ahead of it */
        if (i < at && (i = at) >= n) break;
        check_one(k, i, f);
    }
    __sync_synchronize();
    ahead_busy = 0;
}
void zd_check_help(int (*waiting)(void))                 /* the game's thread, with nothing else to do as long as waiting() */
{
    __atomic_add_fetch(&helping, 1, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&ahead_stop, __ATOMIC_SEQ_CST)) {
        uint32_t f = frame_no, k = f & 1, n;
        for (uint32_t i = njobs[k ^ 1]; i-- > __atomic_load_n(&njobs_out[k], __ATOMIC_RELAXED) && !ahead_stop && waiting();) check_one(k ^ 1, i, f);
        for (int big = 1; big >= 0; big--) {
            n = __atomic_load_n(&njobs_out[k], __ATOMIC_ACQUIRE);
            for (uint32_t i = 0; i < n && !ahead_stop && waiting(); i++)
                if (!big || (jobs[k][i].of == sent_hash && ((const Sent *)jobs[k][i].what)->n >= 16384)) check_one(k, i, f + 1);
        }
    }
    __atomic_sub_fetch(&helping, 1, __ATOMIC_SEQ_CST);
}
static void ahead_end(void)                              /* nobody reads the lists of what to check until ahead_begin() */
{
    __atomic_store_n(&ahead_stop, 1, __ATOMIC_SEQ_CST);
    while (ahead_busy || __atomic_load_n(&helping, __ATOMIC_SEQ_CST)) { if (zd_be_yield) zd_be_yield(); }
}
static void ahead_begin(void)                            /* a new frame */
{
    ahead_end();
    frame_no++;
    njobs[frame_no & 1] = njobs_out[frame_no & 1] = 0;
    __atomic_store_n(&ahead_stop, 0, __ATOMIC_SEQ_CST);
    if (zd_be_check) { ahead_busy = 1; __sync_synchronize(); zd_be_check(); }
}
void zd_check_none(void) { ahead_busy = 0; }
static Sent sent[1024];
static int of_frame;                                     /* the list is one of a frame's; others send buffers that are filled again at once */
static uint32_t sent_check(const uint8_t *p, uint32_t n)
{
    Sent *s = &sent[((uint32_t)(uintptr_t)p >> 4 ^ n >> 6) * 0x9E3779B1u >> 22];
    if ((s->p != p || s->n != n) && (s->c.done == frame_no || s->c.done + 1 == frame_no)) s = &sent[(s - sent) ^ 1];      /* taken: the one beside it */
    if (s->p != p || s->n != n) {
        if (s->c.done == frame_no || s->c.done + 1 == frame_no) return hash(p, n);     /* another one has the place, and may be read by the other thread */
        s->p = p; s->n = n; memset(&s->c, 0, sizeof s->c);
    }
    return check(&s->c, sent_hash, s);
}

/* A block stays line by line, as it was sent, until something needs it in the GS's order: textures are nearly always read
 * in the format they were sent in, and both ways are then plain copies. */
static uint8_t lines_of[16384];                          /* 0: the GS's order; else 1 + the format */

/* Sheets that take turns in the same place are sent again every frame, and nobody reads them: the textures made of them are known by their
 * versions. So what comes a second time is kept, once, and its blocks only say where they are; the bytes follow when something reads them. */
#define SHEET (200u << 10)
enum { SHEETS = 16, IN_EDGE = 255 };
static struct { uint32_t ver, bytes, row, used; } sheets[SHEETS];           /* row: bytes from line to line */
static uint8_t sheet_mem[SHEETS][SHEET], sheet_of[16384];     /* 1 + the sheet that has the block's bytes, or IN_EDGE: edge[sheet_at] has them; then lines_of is set too */
static uint32_t sheet_at[16384], sheet_seen[64];
enum { SMALL = 8, NSMALL = 512, EDGES = 1024, EDGES_OF_ONE = 128, EDGES_OF_SMALL = 6 };
static struct { uint32_t ver; uint16_t k, at; uint8_t lines, bytes[256]; } edge[EDGES + NSMALL * EDGES_OF_SMALL];      /* what a transfer left in a block: keep(). The second part is for small ones */
static void bring(uint32_t at)
{
    if (!sheet_of[at]) return;
    if (sheet_of[at] == IN_EDGE) { memcpy(zd_gsm + 256 * at, edge[sheet_at[at]].bytes, 256); sheet_of[at] = 0; return; }
    uint32_t i = sheet_of[at] - 1u, h = layout(lines_of[at] - 1)->h, n = 256 / h;
    const uint8_t *s = sheet_mem[i] + sheet_at[at];
    uint8_t *d = zd_gsm + 256 * at;
    for (uint32_t y = 0; y < h; y++, s += sheets[i].row, d += n) memcpy(d, s, n);
    sheet_of[at] = 0;
}
static int sheet(const uint8_t *p, uint32_t bytes, uint32_t row, uint32_t ver)    /* 1 + where it is kept; 0: it is not */
{
    static uint32_t now;
    uint32_t old = 0;
    if (bytes > SHEET || bytes < 4096 || !ver) return 0;
    now++;
    for (uint32_t i = 0; i < SHEETS; i++) {
        if (sheets[i].ver == ver && sheets[i].bytes == bytes && sheets[i].row == row) { sheets[i].used = now; return 1 + (int)i; }
        if (sheets[i].used < sheets[old].used) old = i;
    }
    if (sheets[old].ver && now - sheets[old].used < 64) return 0;                                   /* all in use: they would only push each other out */
    if (sheet_seen[ver >> 26] != ver) { sheet_seen[ver >> 26] = ver; return 0; }                    /* the first time */
    if (sheets[old].ver) for (uint32_t at = 0; at < 16384; at++) if (sheet_of[at] == 1 + old) bring(at);
    memcpy(sheet_mem[old], p, bytes);
    sheets[old].ver = ver; sheets[old].bytes = bytes; sheets[old].row = row; sheets[old].used = now;
    return 1 + (int)old;
}
static void settle(uint32_t at)
{
    if (!lines_of[at]) return;
    bring(at);
    int psm = lines_of[at] - 1, bits = bpp(psm);
    const Block *b = layout(psm);
    uint8_t *d = zd_gsm + 256 * at, s[256];
    lines_of[at] = 0;
    memcpy(s, d, 256);
    if (bits == 4) memset(d, 0, 256);
    for (uint32_t i = 0; i < b->n; i++) {
        uint32_t to = b->to[i];
        if (bits == 32) memcpy(d + 4 * to, s + 4 * i, 4);
        else if (bits == 16) memcpy(d + 2 * to, s + 2 * i, 2);
        else if (bits == 8) d[to] = s[i];
        else d[to >> 1] |= (uint8_t)((s[i >> 1] >> 4 * (i & 1) & 15) << 4 * (to & 1));
    }
}
static void unsettle(uint32_t at, int psm)                /* the other way: line by line, as this format has them */
{
    if (lines_of[at] == 1 + psm) { bring(at); return; }
    settle(at);
    int bits = bpp(psm);
    const Block *b = layout(psm);
    uint8_t *d = zd_gsm + 256 * at, s[256];
    memcpy(s, d, 256);
    if (bits == 4) memset(d, 0, 256);
    for (uint32_t i = 0; i < b->n; i++) {
        uint32_t from = b->to[i];
        if (bits == 32) memcpy(d + 4 * i, s + 4 * from, 4);
        else if (bits == 16) memcpy(d + 2 * i, s + 2 * from, 2);
        else if (bits == 8) d[i] = s[from];
        else d[i >> 1] |= (uint8_t)((s[from >> 1] >> 4 * (from & 1) & 15) << 4 * (i & 1));
    }
    lines_of[at] = (uint8_t)(1 + psm);
}
void zd_settle(void) { for (uint32_t i = 0; i < 16384; i++) settle(i); }
static inline uint32_t block_of(int psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)      /* any format, any pixel */
{
    int b = bpp(psm);
    if (psm == P8H || psm == P4HL || psm == P4HH || b == 24) b = 32;
    return addr(psm, bp, bw, x, y) * (uint32_t)b / 2048 & 16383;
}

/* A piece laid over a part of a block changes nothing if it did not the last time and the block is still the same. */
static struct { uint32_t at, piece, version; } nothing_new[2048];

/* The same few transfers come in every frame: the blocks they go to, and the state of that memory after the last time. Two may take turns at the same place, so
 * where they come from counts, too. Text is sent letter by letter, 45 transfers a frame of a few blocks each: those of fewer than SMALL have a table of their own, or they would
 * push the sheets out, which are worth more. */
enum { NPLACE = 48 };
typedef struct {
    const uint8_t *from;
    uint32_t place, size, to, ver, state, used; ZdBlocks in;
    uint32_t before, kept, sheet, changed, edges, nedges, room, sums[64];          /* for again_as_before() */
    uint16_t *at;
} Place;
static Place places[NPLACE], small[NSMALL];
static uint16_t places_at[NPLACE][2048], small_at[NSMALL][SMALL];
static Place *place(const uint8_t *from, const Block *b, uint32_t cols, uint32_t rows)
{
    static Place big;
    Place *const all = places;
    static uint32_t now;
    uint32_t to = tx.bp | tx.bw << 14 | (uint32_t)tx.psm << 20 | 1u << 31, pl = tx.x0 | tx.y0 << 16, size = tx.w | tx.h << 16;
    if (cols * rows > 2048) return &big;
    Place *p = all;
    if (cols * rows < SMALL) {
        uint32_t i = (((uint32_t)(uintptr_t)from ^ to * 0x85EBCA6Bu ^ pl * 0xC2B2AE35u ^ size) * 0x9E3779B1u >> 23) & ~1u;      /* two places for each */
        now++;
        for (uint32_t k = i; k < i + 2; k++) if (small[k].from == from && small[k].to == to && small[k].place == pl && small[k].size == size) { small[k].used = now; return &small[k]; }
        if (small[i + 1].used < small[i].used) i++;
        p = &small[i];
        p->used = now; p->at = small_at[i];
    } else {
        now++;
        for (Place *q = all; q < all + NPLACE; q++) {
            if (q->from == from && q->to == to && q->place == pl && q->size == size) { q->used = now; return q; }
            if (q->used < p->used) p = q;
        }
        p->used = now; p->at = places_at[p - all];
    }
    p->from = from; p->to = to; p->place = pl; p->size = size; p->ver = p->state = p->kept = 0;
    p->in.at = block_at(tx.psm, b, tx.bp, tx.bw, tx.x0 - tx.x0 % b->w, tx.y0 - tx.y0 % b->h) & ~31u; p->in.n = 0;
    for (uint32_t y = 0, k = 0; y < rows; y++) for (uint32_t x = 0; x < cols; x++, k++) {
        uint32_t at = block_at(tx.psm, b, tx.bp, tx.bw, tx.x0 - tx.x0 % b->w + x * b->w, tx.y0 - tx.y0 % b->h + y * b->h), n = (at - p->in.at) & 16383;
        p->at[k] = (uint16_t)at;
        if (n > p->in.n) p->in.n = n;
    }
    return p;
}

/* Sheets that lie over each other push each other out in every frame, 2600 blocks in a heavy one, and all comes out as in the frame before. So what a
 * transfer leaves is kept: if it is the same one, and the memory was before it as it was before it the last time, then the blocks only get their numbers
 * again. Those that are more than "in that sheet, there" (at its edges, mostly, and all of a letter) have their bytes in edge[], and are told so: they are copied when something
 * reads them, which is seldom, as the texture made of them is still there. */
static void let_go(uint32_t e)                           /* edge[e] is needed for something else */
{
    const uint32_t at = edge[e].at;
    if (sheet_of[at] == IN_EDGE && sheet_at[at] == e) bring(at);
}
static void keep(Place *pl, uint32_t before, uint32_t in, uint32_t changed, const uint16_t *ks, uint32_t n)
{
    static uint32_t taken, since;
    const uint32_t from = pl->in.at / 32, to = (pl->in.at + pl->in.n) / 32;
    pl->kept = 0;
    if (n > EDGES_OF_ONE || to - from >= 64) return;
    if (pl >= small && pl < small + NSMALL) {
        if (n > EDGES_OF_SMALL) return;
        pl->edges = EDGES + (uint32_t)(pl - small) * EDGES_OF_SMALL;
    } else if (n > pl->room) {
        if (taken + n > EDGES) {                         /* another scene: all anew, but not in every frame */
            if (frame_no - since < 64) return;
            for (Place *q = places; q < places + NPLACE; q++) q->kept = q->room = 0;
            taken = 0; since = frame_no;
        }
        pl->edges = taken; pl->room = n; taken += n;
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t at = pl->at[ks[i]];
        let_go(pl->edges + i);
        bring(at);
        edge[pl->edges + i].at = (uint16_t)at; edge[pl->edges + i].k = ks[i]; edge[pl->edges + i].ver = zd_block_version[at]; edge[pl->edges + i].lines = lines_of[at];
        memcpy(edge[pl->edges + i].bytes, zd_gsm + 256 * at, 256);
    }
    for (uint32_t i = from; i <= to; i++) pl->sums[i - from] = page_sum[i & 511];
    pl->nedges = n; pl->before = before; pl->changed = changed; pl->sheet = in; pl->kept = 1;
}
static void again_as_before(const Place *pl, const Block *b, uint32_t cols, uint32_t rows, uint32_t ox, uint32_t oy)
{
    const uint32_t bits = (uint32_t)bpp(tx.psm), right = b->w * bits / 8, down = b->h * tx.w * bits / 8, end = pl->edges + pl->nedges, from = pl->in.at / 32, to = (pl->in.at + pl->in.n) / 32;
    uint32_t e = pl->edges, k = 0, line = 0u - (oy * tx.w + ox) * bits / 8;
    for (uint32_t y = 0; y < rows; y++, line += down) for (uint32_t x = 0, first = line; x < cols; x++, k++, first += right) {
        const uint32_t at = pl->at[k];
        if (e < end && edge[e].k == k) {
            zd_block_version[at] = edge[e].ver; lines_of[at] = edge[e].lines;
            if (edge[e].lines) { sheet_of[at] = IN_EDGE; sheet_at[at] = e; }
            else { memcpy(zd_gsm + 256 * at, edge[e].bytes, 256); sheet_of[at] = 0; }
            e++;
        } else {
            zd_block_version[at] = (pl->ver + k) * 0x9E3779B1u; lines_of[at] = (uint8_t)(1 + tx.psm); sheet_of[at] = (uint8_t)pl->sheet;
            sheet_at[at] = first;
        }
    }
    for (uint32_t i = from; i <= to; i++) page_sum[i & 511] = pl->sums[i - from];
    zd_uploads += pl->changed;
    zd_stats.again++;
}

static void nibbles(uint8_t *d, uint32_t to, const uint8_t *p, uint32_t from, uint32_t n)      /* n texels of four bits, two at a time */
{
    if (n && (to & 1)) { d[to >> 1] = (uint8_t)((d[to >> 1] & 15) | (p[from >> 1] >> 4 * (from & 1) & 15) << 4); from++; to++; n--; }
    uint8_t *o = d + (to >> 1);
    const uint8_t *s = p + (from >> 1);
    if (from & 1) for (; n > 1; n -= 2, s++) *o++ = (uint8_t)(s[0] >> 4 | s[1] << 4);
    else for (; n > 1; n -= 2) *o++ = *s++;
    if (n) *o = (uint8_t)((*o & 0xF0) | (s[0] >> 4 * (from & 1) & 15));
}
/* a whole transfer in one piece, at any place; 0: not that */
static int image_blocks(const uint8_t *p, uint32_t n)
{
    int psm = tx.psm, bits = bpp(psm);
    if (psm != P32 && psm != P16 && psm != P16S && psm != P8 && psm != P4) return 0;
    const Block *b = layout(psm);
    uint32_t bytes = ((tx.w * tx.h * (uint32_t)bits + 7) / 8 + 15) & ~15u, ox = tx.x0 % b->w, oy = tx.y0 % b->h, k = 0;
    if (tx.x || tx.y || tx.nrest || n < bytes || tx.x0 + tx.w > 2048 || tx.y0 + tx.h > 2048) return 0;
    uint32_t ver = (of_frame && p >= hle_ram && p + bytes <= hle_ram + hle_ram_end ? sent_check(p, bytes) : hash(p, bytes)) ^ (uint32_t)psm * 0x10001u ^ tx.w << 8 ^ (ox << 6 | oy) * 0x85EBCA6Bu;
    uint32_t cols = (ox + tx.w + b->w - 1) / b->w, rows = (oy + tx.h + b->h - 1) / b->h;
    Place *pl = place(p, b, cols, rows);
    int listed = cols * rows <= 2048;
    const uint32_t before = listed ? zd_state_of(pl->in) : 0;
    if (listed && pl->ver == ver && pl->state == before) { tx.on = 0; return 1; }       /* it is all there still */
    uint32_t line = tx.w * (uint32_t)bits;
    int in = line & 7 ? 0 : sheet(p, bytes, line / 8, ver);
    if (listed && pl->kept && pl->ver == ver && pl->before == before && pl->sheet == (uint32_t)in) { again_as_before(pl, b, cols, rows, ox, oy); tx.on = 0; return 1; }
    static uint16_t slow[2048];                          /* blocks that are more than a place in a sheet */
    uint32_t nslow = 0;
    uint32_t changed = 0;                                /* the same bytes again, nearly always: then what is known of textures stays true */
    for (uint32_t by = 0; by < oy + tx.h; by += b->h) for (uint32_t bx = 0; bx < ox + tx.w; bx += b->w, k++) {
        uint32_t at = listed ? pl->at[k] : block_at(psm, b, tx.bp, tx.bw, tx.x0 - ox + bx, tx.y0 - oy + by), v = (ver + k) * 0x9E3779B1u;
        uint32_t l = bx < ox ? ox - bx : 0, t = by < oy ? oy - by : 0;                                     /* the part of the block that is sent */
        uint32_t r = ox + tx.w - bx < b->w ? ox + tx.w - bx : b->w, e = oy + tx.h - by < b->h ? oy + tx.h - by : b->h;
        int part = l || t || r < b->w || e < b->h;
        uint32_t slot = (v ^ at) >> 21;
        const uint32_t first = ((by - oy) * tx.w + bx - ox) * (uint32_t)bits;              /* not in a part: by >= oy, bx >= ox */
        if (listed && (part || !in || (first & 7))) slow[nslow++] = (uint16_t)k;
        if (part) {
            if (nothing_new[slot].at == at && nothing_new[slot].piece == v && nothing_new[slot].version == zd_block_version[at]) continue;
            unsettle(at, psm);
        } else {
            if (zd_block_version[at] == v) continue;
            set_version(at, v); changed = 1;
            lines_of[at] = (uint8_t)(1 + psm);
            sheet_of[at] = 0;
            if (in && !(first & 7)) { sheet_of[at] = (uint8_t)in; sheet_at[at] = first / 8; continue; }
        }
        zd_stats.blocks++;
        uint8_t *d = zd_gsm + 256 * at;
        for (uint32_t y = t; y < e; y++) {
            uint32_t from = (by + y - oy) * tx.w + bx + l - ox, to = y * b->w + l, len = r - l;            /* in pixels */
            if (bits > 4 || !((from | to | len) & 1)) memcpy(d + to * (uint32_t)bits / 8, p + from * (uint32_t)bits / 8, len * (uint32_t)bits / 8);
            else nibbles(d, to, p, from, len);
        }
        if (part) {
            uint32_t was = zd_block_version[at];
            set_version(at, hash(d, 256) ^ (uint32_t)psm);
            changed |= zd_block_version[at] != was;
            nothing_new[slot].at = at; nothing_new[slot].piece = v; nothing_new[slot].version = zd_block_version[at];
        }
    }
    zd_uploads += changed;
    if (listed) { keep(pl, before, (uint32_t)in, changed, slow, nslow); pl->ver = ver; pl->state = zd_state_of(pl->in); }
    tx.on = 0;
    return 1;
}

static void touch(uint32_t ver)                          /* after a transfer done pixel by pixel */
{
    zd_uploads++;
    const Block *b = layout(tx.psm);
    for (uint32_t y = tx.y0 - tx.y0 % b->h; y < tx.y0 + tx.h; y += b->h) for (uint32_t x = tx.x0 - tx.x0 % b->w; x < tx.x0 + tx.w; x += b->w) {
        uint32_t at = block_of(tx.psm, tx.bp, tx.bw, x, y);
        set_version(at, (zd_block_version[at] ^ ver ^ x << 16 ^ y) * 0x9E3779B1u + 1);
    }
}
static struct { uint32_t to; uint16_t w, h; } sheet_sent[256];       /* the size of what was sent there last */
ZdLost zd_lost;
static void image(const uint8_t *p, uint32_t n)
{
    int b = bpp(tx.psm);
    static uint32_t ver;
    if (zd_be_picture) {                                 /* movies: only stamps, see zoe_movie.h */
        static uint32_t at = ~0u;
        uint32_t w[4] = {0};
        if (tx.w == 16 && tx.h == 16 && n == 1024 && tx.psm == P32) memcpy(w, p, 16);
        if (w[0] == ZOE_MOVIE_STAMP && w[3] == ~w[1]) {
            if (!tx.x0 && !tx.y0) { zd_be_picture(at = tx.bp, w[1], w[2] % ZOE_MOVIE_ROWS * 16); zd_uploads++; }       /* counted: both halves go to one place */
            tx.on = 0;
            return;
        }
        if (at != ~0u && ((tx.bp - at) & 16383) < 0x600) {
            zd_lost = (ZdLost){tx.bp, (uint32_t)tx.psm, tx.w, tx.h, tx.x0, tx.y0, n, 0};
            memcpy(&zd_lost.first, p, n < 4 ? n : 4);
            zd_be_picture(at = ~0u, 0, 0);
        }       /* something else is there now */
    }
    zd_stats.upload_bytes += n;
    zd_at = ZD_AT_UPLOAD;
    if (!tx.x0 && !tx.y0) { const uint32_t to = tx.bp | tx.bw << 14 | (uint32_t)tx.psm << 20, i = to * 0x9E3779B1u >> 24; sheet_sent[i].to = to; sheet_sent[i].w = (uint16_t)tx.w; sheet_sent[i].h = (uint16_t)tx.h; }
    if (image_blocks(p, n)) { zd_at = ZD_AT_LISTS; return; }
    ver = (tx.x || tx.y ? ver : 0) * 31 + hash(p, n);
    while (n && tx.on) {
        uint32_t v[2], k = 1;
        if (b >= 8) {
            int need = b / 8;
            while (tx.nrest < need && n) { tx.rest[tx.nrest++] = *p++; n--; }
            if (tx.nrest < need) return;
            v[0] = 0;
            memcpy(v, tx.rest, (size_t)need);
            tx.nrest = 0;
        } else { v[0] = *p & 15; v[1] = *p >> 4; p++; n--; k = 2; }
        for (uint32_t i = 0; i < k && tx.on; i++) {
            settle(block_of(tx.psm, tx.bp, tx.bw, (tx.x0 + tx.x) & 2047, (tx.y0 + tx.y) & 2047));
            wr(tx.psm, tx.bp, tx.bw, (tx.x0 + tx.x) & 2047, (tx.y0 + tx.y) & 2047, v[i]);
            if (++tx.x == tx.w) { tx.x = 0; if (++tx.y == tx.h) { tx.on = 0; touch(ver); } }
        }
    }
}

static inline uint32_t mix(uint32_t v, uint32_t b) { v = (v ^ b) * 0x9E3779B1u; return v ^ v >> 15; }
static int tile(uint64_t clamp, int v, uint32_t size, uint32_t *at, uint32_t *len)       /* GS "region repeat": a tile of a sheet */
{
    uint32_t mask = clamp >> (v ? 24 : 4) & 1023, fix = clamp >> (v ? 34 : 14) & 1023;
    if ((clamp >> (v ? 2 : 0) & 3) != 3 || (mask & (mask + 1)) || (fix & mask) || fix + mask + 1 > size) return 0;
    *at = fix; *len = mask + 1;
    return 1;
}
/* The steps of an animated texture are small pictures at one address after the other, each called 512x512: a quarter of a megabyte to read
 * for each, of which the model shows a corner. So of a large texture only the part is taken that the coordinates reach. */
int zd_no_sent;
static void uv_reach(const ZdVertI *v, uint32_t n, int16_t *to)
{
    int lo = 0, a = 0, b = 0;
    for (; n; n--, v++) { lo |= v->uv[0] | v->uv[1]; if (v->uv[0] > a) a = v->uv[0]; if (v->uv[1] > b) b = v->uv[1]; }
    if (lo < 0 || a > 4096 || b > 4096) a = b = 0;
    to[0] = (int16_t)a; to[1] = (int16_t)b;
}
/* Better still: what was sent there. A sheet of 168 x 132 is called 512x512, too, and with what lies behind it, other sheets that change, it was read anew, 6 ms each time */
static void only_part(const ZdDraw *d, const ZdVertI *v, ZdRect *r)
{
    int16_t to[2] = {d->uv_to[0], d->uv_to[1]};
    uint32_t w, h;
    const uint32_t from = (uint32_t)d->tex0 & 0x3FFFFFF, i = from * 0x9E3779B1u >> 24;
    if (r->w * r->h < 1u << 16 || d->kind > ZD_TINT_POINT || (d->clamp & 3) == 3 || (d->clamp >> 2 & 3) == 3) return;
    if (!d->fixed) uv_reach(v, d->nverts, to);
    if (!to[0] && !to[1]) return;
    if (sheet_sent[i].to == from && !zd_no_sent && (((uint32_t)to[0] * r->w) >> 12) <= sheet_sent[i].w && (((uint32_t)to[1] * r->h) >> 12) <= sheet_sent[i].h) {
        w = (sheet_sent[i].w + 32u) & ~31u; h = (sheet_sent[i].h + 16u) & ~15u;      /* one texel more, here too */
        if (w > r->w) w = r->w;
        if (h > r->h) h = r->h;
        if (w * h < r->w * r->h) { r->w = w; r->h = h; r->part = 2; return; }
    }
    w = 2u << (31 - __builtin_clz(((uint32_t)to[0] * r->w >> 12) + 1 | 32));       /* powers of two from 64: models that share a sheet share its parts; */
    h = 2u << (31 - __builtin_clz(((uint32_t)to[1] * r->h >> 12) + 1 | 32));       /* one texel more than reached, for the filtering */
    if (w > r->w) w = r->w;
    if (h > r->h) h = r->h;
    if (w * h * 16 > r->w * r->h) return;     /* not less: many models share a sheet, and each of its parts is one more texture */
    r->w = w; r->h = h; r->part = 1;
}
ZdRect zd_tex_rect(const ZdDraw *d, const void *verts)
{
    uint32_t h = 1u << (d->tex0 >> 30 & 15);
    ZdRect r = {0, 0, 1u << (d->tex0 >> 26 & 15), h, 0};
    if (!d->is_float) only_part(d, verts, &r);
    if (r.part) return r;
    tile(d->clamp, 0, r.w, &r.x, &r.w);
    if (tile(d->clamp, 1, h, &r.y, &r.h) || !d->is_float) return r;
    const ZdVertF *f = verts;
    float hi = 0;
    for (uint32_t i = 0; i < d->nverts; i++) {
        float v = f[i].uv[2] == 1 ? f[i].uv[1] : f[i].uv[1] / f[i].uv[2];
        if (!(v >= 0 && v <= 1)) return r;
        if (v > hi) hi = v;
    }
    uint32_t n = ((uint32_t)(hi * (float)h) + 1 + 15) & ~15u;
    if (n < h) r.h = n;
    return r;
}
uint32_t zd_tex_version(uint64_t t, ZdRect r, ZdBlocks *in)
{
    int psm = t >> 20 & 63;
    if (psm != P8 && psm != P4 && psm != P16 && psm != P16S) psm = P32;
    const Block *b = layout(psm);
    uint32_t bp = t & 0x3FFF, bw = t >> 14 & 63, v = r.w << 16 ^ r.h;
    in->at = block_at(psm, b, bp, bw, r.x, r.y) & ~31u; in->n = 0;     /* the blocks of a page are in no order: counted from the page */
    for (uint32_t y = r.y - r.y % b->h; y < r.y + r.h; y += b->h) for (uint32_t x = r.x - r.x % b->w; x < r.x + r.w; x += b->w) {
        uint32_t at = block_at(psm, b, bp, bw, x, y), n = (at - in->at) & 16383;
        v = mix(v, zd_block_version[at]);
        if (n > in->n) in->n = n;
    }
    return v;
}
uint32_t zd_tex_changes(uint64_t t, ZdRect r, uint32_t *known, uint16_t (*xy)[2], uint32_t max)
{
    int psm = t >> 20 & 63;
    const Block *b = layout(psm);
    uint32_t bp = t & 0x3FFF, bw = t >> 14 & 63, n = 0;
    for (uint32_t y = 0; y < r.h; y += b->h) for (uint32_t x = 0; x < r.w; x += b->w, known++) {
        uint32_t v = zd_block_version[block_at(psm, b, bp, bw, r.x + x, r.y + y)];
        if (v == *known) continue;
        *known = v;
        if (n < max) { xy[n][0] = (uint16_t)x; xy[n][1] = (uint16_t)y; }
        n++;
    }
    return n;
}
uint32_t zd_palette_version(uint64_t t)
{
    int psm = t >> 20 & 63;
    uint32_t cbp = t >> 37 & 0x3FFF, n = psm == P8 || psm == P8H ? 4 : 1, v = n;
    for (uint32_t i = 0; i < n; i++) v = mix(v, zd_block_version[(cbp + i) & 16383]);
    return v;
}
void zd_tex_read(uint64_t t, ZdRect r, uint8_t *out, uint32_t stride)
{
    int psm = t >> 20 & 63;
    uint32_t w = r.w, h = r.h, bp = t & 0x3FFF, bw = t >> 14 & 63;
    if (psm == P8 || psm == P4) {
        const Block *b = layout(psm);
        if (w % b->w == 0 && h % b->h == 0 && r.x % b->w == 0 && r.y % b->h == 0) {
            for (uint32_t y = 0; y < h; y += b->h) for (uint32_t x = 0; x < w; x += b->w) {
                uint32_t at = block_at(psm, b, bp, bw, r.x + x, r.y + y);
                const uint8_t *s = zd_gsm + 256 * at;
                uint8_t *d = out + y * stride + (psm == P8 ? x : x / 2);
                if (x + b->w < w) for (int k = 0, n = block_at(psm, b, bp, bw, r.x + x + b->w, r.y + y); k < 256; k += 32) __builtin_prefetch(zd_gsm + 256 * n + k);
                if (lines_of[at] == 1 + psm) { bring(at); for (int j = 0; j < 16; j++, d += stride, s += 16) memcpy(d, s, 16); continue; }
                settle(at);
                block_lines(b->to, psm == P8 ? 8 : 4, s, d, stride);
            }
            return;
        }
    }
    for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
        settle(block_of(psm, bp, bw, r.x + x, r.y + y));
        uint32_t v = rd(psm, bp, bw, r.x + x, r.y + y);
        uint8_t *d = out + y * stride;
        if (psm == P4 || psm == P4HL || psm == P4HH) d[x / 2] = (uint8_t)(x & 1 ? (d[x / 2] & 15) | v << 4 : v);
        else if (psm == P8 || psm == P8H) d[x] = (uint8_t)v;
        else {
            if (bpp(psm) == 16) v = (v & 31) << 3 | (v >> 5 & 31) << 11 | (v >> 10 & 31) << 19 | (v & 0x8000 ? 0x80000000u : 0);
            memcpy(d + 4 * x, &v, 4);
        }
    }
}
uint32_t zd_palette(uint64_t t, uint32_t *out)
{
    int psm = t >> 20 & 63;
    uint32_t n = psm == P8 || psm == P8H ? 256 : 16, cbp = t >> 37 & 0x3FFF, cpsm = t >> 51 & 15;
    int cp = cpsm == 0 ? P32 : cpsm == 1 ? P24 : cpsm == 2 ? P16 : P16S;
    for (uint32_t i = 0; i < (n == 256 ? 4u : 1u); i++) settle((cbp + i) & 16383);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = n == 16 ? i : (i & 0xE7) | (i & 8) << 1 | (i & 16) >> 1, v = n == 16 ? rd(cp, cbp, 1, k & 7, k >> 3) : rd(cp, cbp, 1, k & 15, k >> 4);
        if (cpsm >= 2) v = (v & 31) << 3 | (v >> 5 & 31) << 11 | (v >> 10 & 31) << 19 | (v & 0x8000 ? 0x80000000u : 0);
        out[i] = v;
    }
    return n;
}

static uint32_t const_gen = 1;
/* The two pictures are at 0 and 0x40. The menu's preview is drawn into a third buffer, after its depth was cleared by drawing into the
 * depth buffer, and then laid over the picture at the same place. Here it goes into the picture at once and the laying over is left
 * out: no other buffer is needed. (What is behind the preview does not shine through, a quarter as bright, as it should.) */
static uint32_t shown = ~0u;                             /* the picture being drawn */
static uint32_t aside;                                   /* the third buffer as a texture (address, width, format of TEX0), if this picture used it;
                                                          * later the same memory may hold the font */
static int is_picture(uint64_t frame) { return !(frame & 0x1BF) && (frame >> 24 & 63) < 0x30; }
static void at_depth_0(ZdDraw *d)
{
    static ZdConst k;
    k = *d->k;
    for (int i = 1; i < 6; i++) k.m[i][2] = 0;
    d->k = &k; d->const_gen = ++const_gen; const_gen++;
}
static int elsewhere(ZdDraw *d)                          /* 0: not to be drawn */
{
    if (is_picture(d->frame)) return !(aside && (d->prim & 0x10) && (uint32_t)(d->tex0 & 0x3FFFFFF) == aside);
    uint64_t to = (d->frame & 0x3F0000) | (shown & 0x1FF);
    if ((d->frame >> 24 & 63) < 0x30) {
        aside = (uint32_t)((d->frame & 0x1FF) << 5 | (d->frame >> 16 & 63) << 14 | (d->frame >> 24 & 63) << 20); d->frame = to | 0xFF000000ull << 32;
        /* clearing it, whatever the depth: only where the depth was cleared, for the window's frame lies around that */
        if (d->k && d->kind == ZD_FLAT && (d->test >> 16 & 7) == 3) { at_depth_0(d); d->test = (d->test & ~0x70000ull) | 0x50000; }
        return 1;
    }
    if (!d->k || d->kind != ZD_FLAT) return 0;           /* the depth buffer: a depth of 0 (black) everywhere */
    at_depth_0(d);
    d->frame = to | 0xFFFFFFFFull << 32; d->zbuf &= ~(1ull << 32); d->test = 0x30000; d->prim &= ~0x50u;
    return 1;
}
static void held_out(void);
static int holding;                                      /* the batches of the list that is written down are not drawn yet */
static int state(ZdDraw *d, uint32_t prim)               /* 0: not to be drawn */
{
    int cx = prim >> 9 & 1;
    d->prim = prim;
    d->tex0 = gr[6 + cx]; d->clamp = gr[8 + cx]; d->tex1 = gr[0x14 + cx]; d->alpha = gr[0x42 + cx]; d->test = gr[0x47 + cx];
    d->frame = gr[0x4C + cx]; d->zbuf = gr[0x4E + cx]; d->scissor = gr[0x40 + cx]; d->xyoffset = gr[0x18 + cx];
    d->texa = gr[0x3B]; d->fogcol = gr[0x3D]; d->colclamp = gr[0x46]; d->pabe = gr[0x49]; d->fba = gr[0x4A + cx];
    if (preparing) { d->zbuf &= ~(1ull << 32); return 1; }       /* supposed to write its depth */
    if (holding && !is_picture(d->frame)) held_out();
    return aside || !is_picture(d->frame) ? elsewhere(d) : 1;
}

static void gs_vertex(uint32_t x, uint32_t y, uint32_t z, int kick)
{
    static const int need[8] = {1, 2, 2, 3, 3, 3, 2, 99};
    static const uint16_t idx[3] = {0, 1, 2};
    int type = gr[0] & 7;
    ZdVertF *v = &pv.cur;
    v->p[0] = (float)x / 16; v->p[1] = (float)y / 16; v->p[2] = (float)z;
    v->uv[2] = pv.q;
    uint32_t prim = gr[0x1A] & 1 ? (uint32_t)gr[0] : (uint32_t)((gr[0] & 7) | (gr[0x1B] & 0x7F8));
    if (prim & 0x100) {
        uint64_t t = gr[6 + (prim >> 9 & 1)];
        v->uv[0] = (float)pv.u / (float)(16 << (t >> 26 & 15)); v->uv[1] = (float)pv.vv / (float)(16 << (t >> 30 & 15)); v->uv[2] = 1;
    }
    pv.v[pv.n++] = *v;
    if (pv.n < need[type]) { if (pv.n > 2) pv.n = 2; return; }
    if (kick) {
        ZdDraw d = {0};
        int seen = state(&d, prim & ~0x100u);
        d.kind = d.base = ZD_SCREEN; d.is_float = 1; d.nverts = d.nidx = (uint32_t)need[type];
        d.hdr[0][0] = (float)pv.fog;
        if (holding) held_out();
        if (seen) zd_be_draw(&d, pv.v, idx);
        zd_stats.batches++; zd_stats.verts += d.nverts;
    }
    switch (type) {
    case 2: pv.v[0] = pv.v[1]; pv.n = 1; break;
    case 4: pv.v[0] = pv.v[1]; pv.v[1] = pv.v[2]; pv.n = 2; break;
    case 5: pv.v[1] = pv.v[2]; pv.n = 2; break;
    default: pv.n = 0;
    }
}
static const uint8_t KEPT[8] = {6, 7, 8, 9, 0x42, 0x43, 0x47, 0x48};         /* TEX0, CLAMP, ALPHA, TEST, of both contexts */
static void rec_bad(void);
static void rec_reg(uint32_t r);
static void shelves(void);
static void tail_put(void);
static int models_full;
static void gsreg(uint32_t r, uint64_t v)
{
    if (preparing && !memchr(KEPT, (int)r, sizeof KEPT)) { rec_bad(); return; }
    if (recording) rec_reg(r & 0xFF);
    if (r == 0x4C && (v & 0x1FF) != shown && is_picture(v)) { shown = v & 0x1FF; aside = 0; if (zd_be_flip) zd_be_flip(); shelves(); ahead_begin(); }       /* the other one: a new frame */
    float *uv = pv.cur.uv;
    switch (r & 0xFF) {
    case 0x00: gr[0] = v; pv.n = 0; return;
    case 0x01: { uint32_t q = (uint32_t)(v >> 32); for (int k = 0; k < 4; k++) pv.cur.c[k] = (uint8_t)(v >> 8 * k); memcpy(&pv.q, &q, 4); return; }
    case 0x02: memcpy(uv, &v, 8); return;
    case 0x03: pv.u = v & 0x3FFF; pv.vv = v >> 16 & 0x3FFF; return;
    case 0x04: case 0x0C: pv.fog = (uint32_t)(v >> 56); gs_vertex(v & 0xFFFF, v >> 16 & 0xFFFF, v >> 32 & 0xFFFFFF, r == 4); return;
    case 0x05: case 0x0D: gs_vertex(v & 0xFFFF, v >> 16 & 0xFFFF, (uint32_t)(v >> 32), r == 5); return;
    case 0x0A: pv.fog = (uint32_t)(v >> 56); return;
    case 0x16: case 0x17: { uint64_t m = 0xFFFFFFE003F00000ull; gr[r - 0x10] = (gr[r - 0x10] & ~m) | (v & m); return; }
    case 0x53: {
        gr[0x53] = v;
        uint64_t bb = gr[0x50], tp = gr[0x51];
        memset(&tx, 0, sizeof tx);
        tx.w = gr[0x52] & 0xFFF; tx.h = gr[0x52] >> 32 & 0xFFF;
        tx.x0 = tp >> 32 & 0x7FF; tx.y0 = tp >> 48 & 0x7FF;
        tx.bp = bb >> 32 & 0x3FFF; tx.bw = bb >> 48 & 63; tx.psm = bb >> 56 & 63;
        if ((v & 3) == 0) tx.on = tx.w && tx.h;
        else if ((v & 3) == 2) {
            /* the picture so far, for what is invisible and bends what lies behind it. Pixel by pixel it took core 1 50 ms */
            if (zd_be_grab && !(bb >> 24 & 0x3E) && tx.psm < 2 && !tp && !(tx.bp & 31) && !(bb & 0x37FF) && (bb >> 16 & 63) == 8 && tx.w == 512 && tx.h >= 200) { zd_be_grab(tx.bp, (bb & 0x3FFF) == (shown & 0x1FF) << 5); return; }
            static uint32_t slow;
            if (zd_be_grab && tx.w * tx.h > 20000 && slow++ < 20) LOG("zoe_draw: %ux%u copied pixel by pixel, from %x to %x, formats %x %x, pass %u\n", tx.w, tx.h, (unsigned)(bb & 0x3FFF), tx.bp, (unsigned)(bb >> 24 & 63), tx.psm, (unsigned)hle_mainloop_iters);
            for (uint32_t y = 0; y < tx.h; y++) for (uint32_t x = 0; x < tx.w; x++) {
                    settle(block_of(bb >> 24 & 63, bb & 0x3FFF, bb >> 16 & 63, (tp & 0x7FF) + x, (tp >> 16 & 0x7FF) + y));
                    settle(block_of(tx.psm, tx.bp, tx.bw, tx.x0 + x, tx.y0 + y));
                    wr(tx.psm, tx.bp, tx.bw, tx.x0 + x, tx.y0 + y, rd(bb >> 24 & 63, bb & 0x3FFF, bb >> 16 & 63, (tp & 0x7FF) + x, (tp >> 16 & 0x7FF) + y));
                }
            touch(zd_uploads);
        }
        return;
    }
    default: gr[r & 0xFF] = v;
    }
}

typedef struct { uint64_t regs; uint32_t loop, nreg, i, flg, eop, active; } Gif;
static Gif gif2, gif3;
static void gif(Gif *g, const uint8_t *p, uint32_t n)
{
    zd_at = ZD_AT_GIF;
    for (; n; n--, p += 16) {
        uint64_t q[2];
        memcpy(q, p, 16);
        if (!g->active) {
            g->loop = q[0] & 0x7FFF; g->flg = q[0] >> 58 & 3; g->nreg = q[0] >> 60;
            if (!g->nreg) g->nreg = 16;
            g->regs = q[1]; g->i = 0; pv.q = 1;
            if (g->loop && g->flg == 0 && (q[0] >> 46 & 1)) gsreg(0, q[0] >> 47 & 0x7FF);
            g->active = g->loop != 0;
            continue;
        }
        if (g->flg == 0) {
            uint32_t r = g->regs >> 4 * g->i & 15, w[4];
            memcpy(w, q, 16);
            switch (r) {
            case 1: for (int k = 0; k < 4; k++) pv.cur.c[k] = (uint8_t)w[k]; break;
            case 2: memcpy(pv.cur.uv, w, 8); memcpy(&pv.q, &w[2], 4); break;
            case 3: pv.u = w[0] & 0x3FFF; pv.vv = w[1] & 0x3FFF; break;
            case 4: case 12: pv.fog = w[3] >> 4 & 255; gs_vertex(w[0] & 0xFFFF, w[1] & 0xFFFF, w[2] >> 4 & 0xFFFFFF, !(w[3] >> 15 & 1) && r == 4); break;
            case 5: case 13: gs_vertex(w[0] & 0xFFFF, w[1] & 0xFFFF, w[2], !(w[3] >> 15 & 1) && r == 5); break;
            case 10: pv.fog = w[3] >> 4 & 255; break;
            case 14: gsreg(w[2] & 0xFF, q[0]); break;
            case 15: break;
            default: gsreg(r, q[0]);
            }
            if (++g->i == g->nreg) { g->i = 0; if (!--g->loop) g->active = 0; }
        } else if (g->flg == 1) {
            for (int h = 0; h < 2 && g->active; h++) {
                uint32_t r = g->regs >> 4 * g->i & 15;
                if (r < 14) gsreg(r, q[h]);
                if (++g->i == g->nreg) { g->i = 0; if (!--g->loop) g->active = 0; }
            }
        } else {
            uint32_t k = g->loop < n ? g->loop : n;
            if (tx.on) { if (holding) held_out(); image(p, 16 * k); }
            g->loop -= k; n -= k - 1; p += 16 * (k - 1);
            if (!g->loop) g->active = 0;
        }
    }
}

/* ------------------------------------------------------------------ batches */
typedef union { uint32_t w[4]; float f[4]; } Q;
static Q vum[1024] __attribute__((aligned(16)));
static ZdConst K;                                        /* what programs 015 and 000 have loaded */
uint64_t zd_const_new = ~0ull;                           /* a bit for each of its rows that has changed since the back end took them */
const ZdConst *const zd_const = &K;
#define ROWS(at, n) (zd_const_new |= ((n) < 64 ? (1ull << (n)) - 1 : ~0ull) << (at))
static int k_old = 1;                                    /* K is not what vum has below 0x40: it is copied at the next program 000 */
static uint32_t main_prog, skip;                         /* skip: MSCNTs that belong to a batch already done */
static struct { uint32_t cl, wl, base, ofst, tops, dbf, mask, row[4], col[4], mode; } vif = {.cl = 1, .wl = 1};
static union Verts { ZdVertI i[256]; ZdVertF f[256]; } bufs[2], *pcur = &bufs[0], *pprev = &bufs[1];      /* this batch's, the one's before */
#define cur (*pcur)
#define prev (*pprev)
static uint16_t idx[768];
static ZdDraw last;                                      /* the batch before: reflections draw it again */
static uint32_t last_n, last_seen;

static void rec_draw(const ZdDraw *d, const ZdVertI *v, int same);
static void rec_material(uint32_t top);
static int rec_failed(void);
static void rec_reads(uint32_t at, uint32_t n);
static void rec_bad(void);
static void rec_unpack(uint32_t a, uint32_t num, uint32_t whole, int m, const uint8_t *s);
static void rec_mask(void);
static uint32_t prepare_as(uint32_t colours);
static int kind_of(uint32_t prog)
{
    switch (prog) {
    case 0x017: case 0x05e: case 0x0a5: case 0x106: return ZD_LIT;
    case 0x24f: case 0x27b: return ZD_TINT;
    case 0x2d6: case 0x30e: return ZD_TINT_POINT;
    case 0x399: return ZD_FLAT;
    case 0x3db: return ZD_FLAT_CLIP;
    }
    return -1;
}
/* Most come in pairs: the second one clips, and leaves out what shows its back where a batch says so. The game takes one or the other for the same list, by where the thing
 * is in the picture; in all else they are the same, so a kept model serves both, and these two are looked at when it is drawn. So is the point light, which 2d6 and 30e have
 * and 24f and 27b do not: nothing in the list says which of them it will be. */
static int clips(uint32_t prog) { return prog == 0x0a5 || prog == 0x106 || prog == 0x27b || prog == 0x30e || prog == 0x3db; }
static uint32_t family(uint32_t prog) { const int k = kind_of(prog); return k < 0 ? prog : 0x800u + (uint32_t)(k == ZD_TINT_POINT ? ZD_TINT : k); }
static float fix(uint32_t v, float s) { return (float)(int32_t)v / s; }
static int16_t s16(float v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : lrintf(v)); }

/* the triangles or lines of a strip, fan or list whose last vertex may be drawn (adc: bit per vertex) */
static uint32_t triangles(uint32_t type, uint32_t n, const uint8_t *adc)
{
    uint32_t k = 0;
    if (type == 1 || type == 2)
        for (uint32_t i = 1; i < n; i += type == 1 ? 2 : 1) {
            if (adc && adc[i]) continue;
            idx[k++] = (uint16_t)(i - 1); idx[k++] = (uint16_t)i;
        }
    else for (uint32_t i = 2; i < n; i++) {
        if (adc && adc[i]) continue;
        if (type == 3) { if (i % 3 != 2) continue; idx[k] = (uint16_t)(i - 2); idx[k + 1] = (uint16_t)(i - 1); }
        else if (type == 4) { idx[k] = (uint16_t)(i - 2 + (i & 1)); idx[k + 1] = (uint16_t)(i - 1 - (i & 1)); }
        else if (type == 5) { idx[k] = 0; idx[k + 1] = (uint16_t)(i - 1); }
        else return 0;
        idx[k + 2] = (uint16_t)i;
        k += 3;
    }
    return k;
}

static const uint32_t *qmem(uint32_t a)
{
    if ((a & 0x80000000u) || (a >> 28) == 7) return (const uint32_t *)(const void *)(hle_spr + (a & 0x3FF0));
    a &= 0x1FFFFFF0;
    if (a < hle_ram_end) return (const uint32_t *)(const void *)(hle_ram + a);
    return zoe_extra && a - ZOE_EXTRA < ZOE_EXTRA_SIZE ? (const uint32_t *)(const void *)(zoe_extra + (a - ZOE_EXTRA)) : NULL;
}
/* The state in front of a batch's vertices: tags with registers after each, up to the tag marked as the last (bit 15). The first
 * has the texture and blending, a second one the depth and alpha test. Returns the length in quadwords. */
static void rec_from(uint32_t at);
static uint32_t state_packet(uint32_t top, int write)
{
    uint32_t a = top + 0xF0, most = vum[(top + 2) & 1023].w[1], k = 0;
    if (most > 32) most = 32;
    while (k < most) {
        const Q *t = &vum[(a + k) & 1023];
        uint32_t n = t->w[0] & 0x7FFF;
        if (n > most - k - 1) n = most - k - 1;
        for (uint32_t i = 1; write && i <= n; i++) { const Q *q = &vum[(a + k + i) & 1023]; uint64_t v; memcpy(&v, q->w, 8); rec_from(a + k + i); gsreg(q->w[2], v); }
        k += 1 + n;
        if (t->w[0] & 0x8000) break;
    }
    return k;
}
static const Q *packets(uint32_t top)                    /* the batch's state packet; returns its GIF tag */
{
    state_packet(top, 1);
    return &vum[(top + 4) & 1023];
}

/* bones: 0, 1 or 2 matrices besides the model's own, at constants b0 and b1. morph: 1 position, 2 and normal, 3 texture,
 * between this batch and the one in the other half */
/* the VU's vertices (texture and bone weights, normal, position; colours after them all, 28.4) to 24 bytes each */
static __attribute__((noinline)) void convert(ZdVertI *o, const Q *v, const Q *c, uint32_t n, int col, uint32_t cat)
{
    for (uint32_t i = 0; i < n; i++, v += 3, o++) {
        for (int k = 0; k < 3; k++) { o->p[k] = (int16_t)v[2].w[k]; o->n[k] = (int16_t)v[1].w[k]; }
        o->uv[0] = (int16_t)v[0].w[0]; o->uv[1] = (int16_t)v[0].w[1]; o->w1 = (int16_t)v[0].w[2]; o->w2 = (int16_t)v[0].w[3];
        if (col && cat + i < 1024) for (int k = 0; k < 4; k++) { int32_t x = (int32_t)c[i].w[k] >> 4; o->c[k] = (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x); }
    }
}
uint64_t (*zd_bench)(void);                              /* set: the parts of one batch are timed, many times over (everything in the cache) */
static void bench(const Q *v, uint32_t type, uint32_t n, uint32_t at)
{
    uint64_t (*us)(void) = zd_bench, t[4];
    zd_bench = NULL;
    static Q from[256], to[256];
    t[0] = us();
    for (int i = 0; i < 2000; i++) convert(cur.i, v, v + 3 * n, n, 1, at + 3 * n);
    t[1] = us();
    for (int i = 0; i < 2000; i++) triangles(type, n, NULL);
    t[2] = us();
    for (int i = 0; i < 2000; i++) { memcpy(to, from, 48 * n); __asm__ volatile("" ::: "memory"); }
    t[3] = us();
    LOG("zoe_draw: in the cache, ns per vertex: convert %u, triangles %u, copy of 48 bytes %u (%u vertices, type %u)\n", (unsigned)((t[1] - t[0]) / 2 / n),
        (unsigned)((t[2] - t[1]) / 2 / n), (unsigned)((t[3] - t[2]) / 2 / n), n, type);
}
static void batch(uint32_t top, int bones, uint32_t b0, uint32_t b1, int morph)
{
    zd_at = ZD_AT_BATCH;
    uint32_t n = vum[top + 2].w[0] & 0x7FFF, at = top + 0xF0 + vum[top + 2].w[1];
    if (preparing) main_prog = prepare_as(at + 3 * n);
    int kind = kind_of(main_prog);
    if (kind < 0) { if (!zd_stats.unknown++) LOG("zoe_draw: unknown VU1 program %03x\n", main_prog); return; }
    if (recording) { rec_reads(top, 3); rec_reads(top + 4, 1); rec_reads(at, 3 * n); if (vum[top + 2].w[1]) rec_reads(top + 0xF0, state_packet(top, 0)); if (morph) rec_bad(); }
    const Q *tag = packets(top);
    if (!n || n > 85 || at + 3 * n > 1024) return;
    uint32_t prim = tag->w[1] >> 15 & 0x7FF;
    uint8_t adc[86];
    ZdDraw d;
    memset(&d, 0, sizeof d);
    d.kind = d.base = (uint8_t)kind; d.bones = (uint8_t)bones; d.bone[0] = (uint8_t)b0; d.bone[1] = (uint8_t)b1;
    d.fixed4 = kind == ZD_LIT; d.is_float = kind == ZD_FLAT || kind == ZD_FLAT_CLIP;
    d.k = &K; d.const_gen = const_gen; d.nverts = n;
    memcpy(d.hdr, vum[top].f, 48);
    d.to_clip = (uint8_t)clips(main_prog);
    d.one_side = (kind == ZD_TINT || kind == ZD_TINT_POINT) && !(vum[top + 2].w[3] & 0x10);
    d.cull = d.one_side && d.to_clip;
    const Q *v = &vum[at];
    uint32_t type = prim & 7;
    if (d.is_float) {
        ZdVertF *o = cur.f;
        for (uint32_t i = 0; i < n; i++, v += 3, o++) {
#ifdef __ARM_NEON                                         /* a fourth word goes where the next thing is written */
            vst1q_f32(o->p, vld1q_f32(v[2].f));
            vst1q_f32(o->uv, vld1q_f32(v[0].f));
            uint16x4_t c = vmovn_u32(vreinterpretq_u32_s32(vcvtq_s32_f32(vld1q_f32(v[1].f))));
            vst1_lane_u32((uint32_t *)(void *)o->c, vreinterpret_u32_u8(vmovn_u16(vcombine_u16(c, c))), 0);
#else
            memcpy(o->uv, v[0].f, 12); memcpy(o->p, v[2].f, 12);
            for (int k = 0; k < 4; k++) o->c[k] = (uint8_t)(int32_t)v[1].f[k];
#endif
            adc[i] = ((v[2].w[3] | vum[8].w[3]) >> 15 & 1) != 0;
        }
        if (type == 6) {                                 /* sprites: two corners become four, all with the second's colour and depth */
            uint32_t m = n / 2, k = 0;
            for (uint32_t i = m; i-- > 0;) {             /* from the end: the result is longer than the source */
                ZdVertF a = cur.f[2 * i], b = cur.f[2 * i + 1], *q = &cur.f[4 * i];
                uint8_t skip_it = adc[2 * i + 1];
                q[0] = q[1] = q[2] = q[3] = b;
                q[0].p[0] = q[2].p[0] = a.p[0]; q[0].p[1] = q[1].p[1] = a.p[1];
                q[0].uv[0] = q[2].uv[0] = a.uv[0]; q[0].uv[1] = q[1].uv[1] = a.uv[1];
                if (!skip_it) {
                    static const uint8_t t[6] = {0, 1, 2, 2, 1, 3};
                    for (int j = 0; j < 6; j++) idx[k++] = (uint16_t)(4 * i + t[j]);
                }
            }
            for (uint32_t a = 0, b = k; a + 6 < b; a += 6) {     /* back in drawing order */
                b -= 6;
                for (int j = 0; j < 6; j++) { uint16_t t = idx[a + j]; idx[a + j] = idx[b + j]; idx[b + j] = t; }
            }
            d.nidx = k; d.nverts = 4 * m;
        } else d.nidx = triangles(type, n, adc);
    } else {
        ZdVertI *o = cur.i;
        const Q *c = v + 3 * n;
        zd_at = ZD_AT_CONVERT;
        convert(o, v, c, n, kind != ZD_LIT, at + 3 * n);
        zd_at = ZD_AT_BATCH;
        if (morph && last_n) {                           /* the other half holds the second shape */
            uint32_t other = top == vif.base ? vif.base + vif.ofst : vif.base;
            const Q *b = &vum[(other + 0xF0 + vum[top + 2].w[1]) & 1023];
            float t = vum[top + 2].f[2];
            o = cur.i;
            for (uint32_t i = 0; i < n && other + 0xF0 + 3 * n < 1024; i++, b += 3, o++) {
                if (morph <= 2) for (int k = 0; k < 3; k++) o->p[k] = s16((float)o->p[k] * (1 - t) + (float)(int32_t)b[2].w[k] * t);
                if (morph == 2) for (int k = 0; k < 3; k++) o->n[k] = s16((float)o->n[k] * (1 - t) + (float)(int32_t)b[1].w[k] * t);
                if (morph == 3) for (int k = 0; k < 2; k++) o->uv[k] = s16((float)o->uv[k] * (1 - t) + (float)(int32_t)b[0].w[k] * t);
            }
        }
        if (zd_bench && n >= 40 && at + 4 * n < 1024) bench(&vum[at], type, n, at);
        zd_at = ZD_AT_INDICES;
        d.nidx = triangles(type, n, NULL);
        zd_at = ZD_AT_BATCH;
    }
    d.lines = type == 1 || type == 2;
    int seen = state(&d, prim);
    zd_stats.batches++; zd_stats.verts += n; zd_stats.tris += d.nidx / 3;
    if (recording) { rec_material(top); rec_draw(&d, cur.i, 0); if (holding && rec_failed()) held_out(); }
    if (d.nidx && seen && !holding) zd_be_draw(&d, &cur, idx);
    zd_at = ZD_AT_BATCH;
    union Verts *t = pcur;
    pcur = pprev; pprev = t;                             /* (9 KB: a copy of it for each batch was a quarter of all the time) */
    last = d; last_n = n; last_seen = (uint32_t)seen;
    zd_at = ZD_AT_LISTS;
}

static void again(uint32_t top, int kind)                /* the previous batch with a texture position made from something else */
{
    zd_at = ZD_AT_AGAIN;
    uint32_t n = vum[top + 2].w[0] & 0x7FFF;
    if (recording) { rec_reads(top + 2, 1); rec_reads(top + 4, 1); if (vum[top + 2].w[1]) rec_reads(top + 0xF0, state_packet(top, 0)); }
    const Q *tag = packets(top);
    if (!last_n || n > last_n || last.is_float) return;
    uint32_t prim = tag->w[1] >> 15 & 0x7FF;
    ZdDraw d = last;
    d.kind = (uint8_t)kind; d.nverts = n; d.k = &K; d.const_gen = const_gen;
    if (kind == ZD_ENV_POS) {                            /* what comes after it takes its colour, too */
        d.flat = last.flat = 1;
        memcpy(d.flat_c, K.m[0x1C], 16); memcpy(last.flat_c, K.m[0x1C], 16);
    }
    d.nidx = triangles(prim & 7, n, NULL);
    int seen = state(&d, prim);
    zd_stats.batches++; zd_stats.verts += n; zd_stats.tris += d.nidx / 3;
    if (recording) { rec_draw(&d, prev.i, 1); if (holding && rec_failed()) held_out(); }
    if (d.nidx && seen && !holding) zd_be_draw(&d, &prev, idx);
}

static void start(uint32_t pc, int cont)
{
    uint32_t top = vif.tops;
    if (pc || cont) tail_put();
    if (preparing && !cont && pc < 0x517) { rec_bad(); return; }
    vif.dbf ^= 1;
    vif.tops = vif.base + (vif.dbf ? vif.ofst : 0);
    if (cont) { if (skip) skip--; else batch(top, 0, 0, 0, 0); return; }
    skip = 0;
    switch (pc) {
    case 0x015: if (recording) rec_bad(); return;                                  /* only chooses where the next MSCNT goes on */
    case 0x000:
        if (recording) rec_bad();
        memcpy(&vum[0x35], &vum[9], 80);
        vum[0x34] = vum[0];
        if (k_old) { memcpy(K.m, vum, sizeof K.m); ROWS(0, 64); }
        else { memcpy(K.m[0x34], &vum[0x34], 96); ROWS(0x34, 6); }          /* the rest was put there when it came */
        k_old = 0;
        main_prog = vum[0].w[0] & 0x7FF;
        const_gen++;
        return;
    case 0x638: case 0x63f: case 0x646: case 0x650: case 0x65a: case 0x65d: {    /* frame, depth and offset of the frame */
        uint32_t t = pc == 0x638 || pc == 0x646 || pc == 0x65a ? 0x2F : 0x32;
        uint64_t v;
        if (pc == 0x646 || pc == 0x650) t++;             /* another buffer, sent just before; 65a and 65d: the picture again */
        Q *f = &vum[t];
        k_old = 1;
        if (pc == 0x638 || pc == 0x63f) { f->w[1] = vum[t + 1].w[1]; }                            /* the frame's write mask */
        memcpy(&v, f->w, 8); gsreg(f->w[2], v);
        return;
    }
    case 0x517: batch(top, 1, 0x16, 0, 0); break;
    case 0x51c: batch(top, 1, 0x12, 0, 0); break;
    case 0x521: batch(top, 1, 0x0e, 0, 0); break;
    case 0x56a: batch(top, 2, 0x12, 0x16, 0); break;
    case 0x573: batch(top, 2, 0x0e, 0x16, 0); break;
    case 0x57c: batch(top, 2, 0x0e, 0x12, 0); break;
    case 0x5d1: batch(top, 0, 0, 0, 1); break;
    case 0x5f2: batch(top, 0, 0, 0, 2); break;
    case 0x616: batch(top, 0, 0, 0, 3); break;
    case 0x660: again(top, ZD_ENV_POS); break;
    case 0x6a6: again(top, ZD_ENV_NORMAL); break;
    case 0x6e8: again(top, ZD_BEND); break;
    case 0x72b: again(top, ZD_BEND_EDGE); break;
    default: if (preparing) rec_bad(); else if (!zd_stats.unknown++) LOG("zoe_draw: unknown VU1 start %03x\n", pc); return;
    }
    skip = 2;
}

/* ------------------------------------------------------------------ VIF1 */
/* quadwords as they are: nearly all of what is unpacked, most in pieces of 1 to 12; most bytes come in batches of effects, up to 144 */
static inline void quads(Q *d, const uint8_t *s, uint32_t n)
{
    __builtin_prefetch(s + 64); __builtin_prefetch(s + 96);
    if (n >= 16) {
        __builtin_prefetch(s + 128); __builtin_prefetch(s + 160);
        for (; n >= 4; n -= 4, d += 4, s += 64) {
            __builtin_prefetch(s + 192); __builtin_prefetch(s + 224);
            const V4 *v = (const V4 *)(const void *)s;
            V4 *o = (V4 *)(void *)d, a = v[0], b = v[1], c = v[2], e = v[3];
            o[0] = a; o[1] = b; o[2] = c; o[3] = e;
        }
    }
    for (; n; n--, d++, s += 16) *(V4 *)(void *)d = *(const V4 *)(const void *)s;
}
static void unpack(uint32_t code, const uint8_t *s)
{
    uint32_t vn = code >> 26 & 3, vl = code >> 24 & 3, num = code >> 16 & 255, a = code & 0x3FF, usn = code >> 14 & 1, m = code >> 28 & 1;
    if (!num) num = 256;
    if (code >> 15 & 1) a += vif.tops;
    if (a + num > 0x40) tail_put();
    if (recording) rec_unpack(a, num, vif.cl == vif.wl && !m && !vif.mode && vn == 3 && vl == 0, (int)m, s);
    if (vif.cl == vif.wl && !m && !vif.mode && a + num <= 1024) {
        if (vn == 3 && vl == 0) {
            quads(&vum[a], s, num);
            if (a < 0x40) { uint32_t k = num < 0x40 - a ? num : 0x40 - a; quads((Q *)(void *)K.m[a], s, k); ROWS(a, k); const_gen++; }
            return;
        }
        if (vn == 2 && vl == 1 && !usn) {
            if (a < 0x40) k_old = 1;
            for (uint32_t i = 0; i < num; i++, s += 6) {
                int16_t h[3];
                memcpy(h, s, 6);
                vum[a + i].w[0] = (uint32_t)(int32_t)h[0]; vum[a + i].w[1] = (uint32_t)(int32_t)h[1]; vum[a + i].w[2] = (uint32_t)(int32_t)h[2];
            }
            return;
        }
    }
    uint32_t cl = vif.cl ? vif.cl : 256, wl = vif.wl ? vif.wl : 256, c = 0;
    for (uint32_t i = 0; i < num; i++) {
        uint32_t v[4] = {0, 0, 0, 0};
        if (wl <= cl || c < cl) {
            for (uint32_t k = 0; k <= vn; k++) {
                if (vl == 0) { memcpy(&v[k], s, 4); s += 4; }
                else if (vl == 1) { uint16_t h; memcpy(&h, s, 2); s += 2; v[k] = usn ? h : (uint32_t)(int32_t)(int16_t)h; }
                else { v[k] = usn ? *s : (uint32_t)(int32_t)(int8_t)*s; s++; }
            }
            if (vn == 0) v[1] = v[2] = v[3] = v[0];
            if (vn == 1) { v[2] = v[0]; v[3] = v[1]; }
        }
        for (uint32_t k = 0; k < 4; k++) {
            uint32_t mm = m ? vif.mask >> (8 * (c < 3 ? c : 3) + 2 * k) & 3 : 0;
            if (mm == 3) continue;
            uint32_t x = mm == 1 ? vif.row[k] : mm == 2 ? vif.col[c < 3 ? c : 3] : v[k];
            if (mm == 0 && vif.mode) { x += vif.row[k]; if (vif.mode == 2) vif.row[k] = x; }
            vum[a & 1023].w[k] = x;
        }
        if ((a & 1023) < 0x40) k_old = 1;
        a++;
        if (++c == wl) { c = 0; if (cl > wl) a += cl - wl; }
    }
}

/* a command's words lie together in the lists except when a DMA tag ends a piece: those are put together here */
static struct { uint32_t need, have, code; uint32_t buf[1024 * 4 + 8]; int direct; } part;
static uint32_t length(uint32_t w)
{
    uint32_t cmd = w >> 24 & 0x7F, num = w >> 16 & 255;
    if (cmd == 0x20) return 1;
    if (cmd == 0x30 || cmd == 0x31) return 4;
    if (cmd == 0x4A) return (num ? num : 256) * 2;
    if (cmd == 0x50 || cmd == 0x51) return ((w & 0xFFFF) ? (w & 0xFFFF) : 65536) * 4;
    if (cmd < 0x60) return 0;
    uint32_t cnt = num ? num : 256, vn = w >> 26 & 3, vl = w >> 24 & 3, cl = vif.cl ? vif.cl : 256, wl = vif.wl ? vif.wl : 256;
    if (wl > cl) cnt = cl * (cnt / wl) + (cnt % wl < cl ? cnt % wl : cl);
    return ((32u >> vl) * (vn + 1) * cnt + 31) / 32;
}
static void command(uint32_t w, const uint32_t *p)
{
    uint32_t cmd = w >> 24 & 0x7F, imm = w & 0xFFFF;
    switch (cmd) {
    case 0x01: vif.cl = imm & 255; vif.wl = imm >> 8; break;
    case 0x02: vif.ofst = imm & 0x3FF; vif.dbf = 0; vif.tops = vif.base; break;
    case 0x03: vif.base = imm & 0x3FF; break;
    case 0x05: vif.mode = imm & 3; break;
    case 0x14: case 0x15: zd_at = ZD_AT_START; start(imm, 0); zd_at = ZD_AT_LISTS; break;
    case 0x17: start(0, 1); break;
    case 0x20: vif.mask = p[0]; if (recording) rec_mask(); break;
    case 0x30: memcpy(vif.row, p, 16); break;
    case 0x31: memcpy(vif.col, p, 16); break;
    default: if (cmd >= 0x60) { zd_at = ZD_AT_UNPACK; unpack(w, (const uint8_t *)p); zd_at = ZD_AT_LISTS; }
    }
}
static void vif_words(const uint32_t *p, uint32_t n)
{
    while (n) {
        if (part.need) {
            uint32_t k = part.need - part.have;
            if (!part.direct && !part.have && k <= n) {  /* the command was in the tag and all its words follow: used where they lie */
                part.need = 0;
                command(part.code, p);
                p += k; n -= k;
                continue;
            }
            if (k > n) k = n;
            if (part.direct) {                           /* whole quadwords as they come */
                uint32_t h = part.have & 3, all = k;
                if (h || (k & 3)) {
                    for (uint32_t i = 0; i < k; i++) { part.buf[h++] = p[i]; if (h == 4) { gif(&gif2, (const uint8_t *)part.buf, 1); h = 0; } }
                } else gif(&gif2, (const uint8_t *)p, all / 4);
            } else if (part.have + k <= sizeof part.buf / 4) memcpy(part.buf + part.have, p, 4 * k);
            part.have += k; p += k; n -= k;
            if (part.have < part.need) return;
            part.need = 0;
            if (!part.direct) command(part.code, part.buf);
            continue;
        }
        if (!*p) { p++; n--; continue; }                 /* a third of the words are NOPs */
        uint32_t w = *p++, l = length(w), cmd = w >> 24 & 0x7F;
        n--;
        if (preparing && (cmd == 0x50 || cmd == 0x51)) { rec_bad(); return; }
        if (l && (l > n || cmd == 0x50 || cmd == 0x51)) { part.need = l; part.have = 0; part.code = w; part.direct = cmd == 0x50 || cmd == 0x51; continue; }
        if (w & 0x7F000000) command(w, p);
        p += l; n -= l;
    }
}

/* ------------------------------------------------------------------ DMA */
/* ------------------------------------------------------------------ models kept
 * Most batches come from lists that are called and never change: a model's strips, a few vertices each, with only textures,
 * blending and bones set in between. The first time such a list is drawn as it comes and written down, all batches with the
 * same material together; after that the groups are drawn. Matrices, lights, the materials' colours (what is hit flashes) and the
 * frame's registers are those of the moment.
 * A list that does anything else, or reads what one before it left, is decoded each time. */
enum { NKEPT = 8 };
typedef struct {                                         /* what a draw needs that is not of the moment: 128 bytes, for a thousand are read each frame */
    uint64_t r[4];                                       /* TEX0, CLAMP, ALPHA, TEST */
    float hdr[2][4], box[6];
    const ZdVertI *v;
    const uint16_t *i;
    uint32_t prim, nverts, nidx;
    int16_t uv_to[2];
    uint8_t nk, own, kind, base, bones, bone[2], fixed4, one_side, lines : 1, moves : 1, flat;     /* nk: constants set before it; own: registers the list has set; moves: r[0] is where TEX0 is */
    uint32_t mat;                                        /* where the game keeps hdr, read anew each time; 0: hdr is part of the list */
} __attribute__((aligned(32))) Group;
typedef struct { uint32_t a, at, n; } Const;             /* n quadwords from the game's memory at a to constant `at`, read anew each time */
typedef struct {                                         /* what every replay reads comes first: three cache lines */
    uint32_t a, family, len, h, first, n, since;         /* since: the frame it was written down in */
    uint8_t state, tries, dbf, cl, wl, skip, wrote[2];   /* state: 1 kept, 2 not possible with these contents. wrote: which of head */
    uint8_t guess;                                       /* prepared, and not drawn yet */
    uint8_t mask_set, regs_set, shiny;                   /* shiny: its groups are in the order of shiny(), right only while it is not see-through */
    uint32_t con, ncon, mask;
    uint32_t tex[2];                                     /* where TEX0 of both contexts is at its end, if that is read anew; else 0 */
    uint32_t mat[2];                                     /* where the first two of each half of head are, as in Group */
    uint32_t ref, nref;                                  /* the list and what it points to: vertices, the materials' colours */
    Check c;
    uint64_t regs[NKEPT];
    Q head[2][5];                                        /* the batches' own constants it leaves in the two halves */
} __attribute__((aligned(32))) Model;
enum { NMODEL = 4096, NGROUP = 16384, NREF = 65536, LREF = 4096, NCON = 4096, RC = 64, RM = 64, RT = 64, RV = 24000, RI = 60000, RB = 2048 };
static Model models[NMODEL];
static Group groups[NGROUP];
_Static_assert(sizeof(void *) > 4 || sizeof(Group) == 128, "a group is four cache lines");
static struct Range { uint32_t a, n; } refs[NREF];
static Const consts[NCON];
/* What is kept stands on eight shelves, filled one after the other. A model that has changed, or is gone, leaves what it had where it is. Forgetting everything when a table was
 * full took two frames of 66 and 110 ms, with 330 models to be written down anew, and came nine times in an hour of play. So the shelf after the one that is being filled is always
 * emptied in time: what is still in use on it is written down again, one model a frame, and what is left when nothing on it was used for SAFE frames goes */
enum { SAFE = 4, LONG_AGO = 3000, OF_ONE = NMODEL / ZD_SHELVES, GROUPS = NGROUP / ZD_SHELVES, REFS = NREF / ZD_SHELVES, CONSTS = NCON / ZD_SHELVES };
static struct { uint32_t models, groups, refs, consts, used; } shelf[ZD_SHELVES];       /* used: the frame in which something on it was, last */
static uint32_t filling, emptied = ZD_SHELVES, moved_in; /* emptied: the shelf being emptied, or ZD_SHELVES */
static uint8_t stands[NMODEL];                           /* 1 + a model's shelf, 0: the place is free */
static uint16_t first_of[NMODEL], next_of[NMODEL], places_free[NMODEL];      /* by address: 1 + a model, and the one after it */
static uint32_t nfree, models_ready, waiting;            /* waiting: groups of models that are prepared and not drawn yet */
int zd_no_models;
static struct {
    int bad;                                             /* why it cannot be kept */
    uint32_t serial, tops, dbf, nb, nv, ni, last_v, mem[1024], src[1024], reg[256];      /* src: where in the game's memory it came from, 0: elsewhere */
    ZdDraw d[RB];
    uint32_t v0[RB], i0[RB], k[RB], after[RB], own[RB], nc, mask_set, far;   /* far: constants other than those of the reflection are set */
    Const c[RC], mats[RM];
    uint32_t nm, mat, m[RB];                             /* materials; that of the last batch; of each */
    uint32_t moves, from, tex[2], t[RB];                 /* moves: TEX0 is read anew each time, from t for each batch; tex: where the two were set from, 0: not known */
    ZdVertI v[RV];
    uint16_t i[RI];
    struct { ZdConst k; uint64_t r[8]; } was;            /* before it: the constants, and the registers of KEPT */
} rec;

static void rec_bad(void) { if (!rec.bad) rec.bad = 1; }
static void rec_mem(uint32_t at, uint32_t n, uint32_t src) { for (uint32_t i = 0; i < n; i++) { rec.mem[(at + i) & 1023] = rec.serial; rec.src[(at + i) & 1023] = src ? src + 16 * i : 0; } }
static void rec_mask(void) { rec.mask_set = 1; }
static int rec_failed(void) { return rec.bad; }
static void rec_reg(uint32_t r)
{
    rec.reg[r] = rec.serial;
    if (r == 6 || r == 7) rec.tex[r - 6] = rec.from;
    rec.from = 0;
    if (holding && !memchr(KEPT, (int)r, NKEPT)) held_out();       /* it cannot be kept, and this may be about where the next ones are drawn */
}
static void rec_from(uint32_t at) { rec.from = recording && rec.mem[at & 1023] == rec.serial ? rec.src[at & 1023] : 0; }      /* the next register comes from there */
/* With which kind of program will it be drawn? Those with a colour for each vertex come with them, and those lit from the normal never do: so in all 586,000 batches looked at */
static uint32_t prepare_as(uint32_t colours)
{
    const int own = colours < 1024 && rec.mem[colours] == rec.serial;
    if (!rec.nv) return own ? 0x24f : 0x017;
    if (!own && main_prog == 0x24f) rec_bad();
    return main_prog;
}
static uint32_t material(uint32_t top)                   /* where the first two constants of a batch came from, if together */
{
    uint32_t a = rec.src[top & 1023];
    return rec.mem[top & 1023] == rec.serial && rec.mem[(top + 1) & 1023] == rec.serial && a && rec.src[(top + 1) & 1023] == a + 16 ? a : 0;
}
static void rec_material(uint32_t top)
{
    uint32_t k = 0;
    rec.mat = material(top);
    while (k < rec.nm && rec.mats[k].a != rec.mat) k++;
    if (!rec.mat || k < rec.nm) return;
    if (rec.nm == RM) { rec.mat = 0; return; }           /* then it counts as a part of the list */
    rec.mats[rec.nm].a = rec.mat; rec.mats[rec.nm++].n = 2;
}
static void rec_draw(const ZdDraw *d, const ZdVertI *v, int same)      /* same: the vertices of the batch before */
{
    if (rec.bad) return;
    if (d->is_float || rec.nb == RB || rec.nv + d->nverts > RV || rec.ni + d->nidx > RI) { rec.bad = 2; return; }
    if (same && !rec.nv) { rec.bad = 6; return; }        /* of a list before this one */
    if (!same) { rec.last_v = rec.nv; memcpy(rec.v + rec.nv, v, sizeof *v * d->nverts); rec.nv += d->nverts; }
    if (!d->nidx) return;
    uint32_t cx = d->prim >> 9 & 1, own = 0;
    for (uint32_t r = cx; r < NKEPT; r += 2) if (rec.reg[KEPT[r]] == rec.serial) own |= 1u << r;
    rec.own[rec.nb] = own; rec.m[rec.nb] = rec.mat; rec.t[rec.nb] = rec.moves && (own >> cx & 1) ? rec.tex[cx] : 0;
    rec.k[rec.nb] = rec.far || d->kind == ZD_ENV_POS ? rec.nc : 0; rec.after[rec.nb] = rec.nc;
    rec.d[rec.nb] = *d; rec.v0[rec.nb] = rec.last_v; rec.i0[rec.nb++] = rec.ni;
    memcpy(rec.i + rec.ni, idx, 2 * d->nidx); rec.ni += d->nidx;
}
static void rec_reads(uint32_t at, uint32_t n)           /* only what the list itself has written may be used */
{
    for (uint32_t i = 0; i < n; i++) if (rec.mem[(at + i) & 1023] != rec.serial) rec.bad = 3;
}
static int same_group(uint32_t i, uint32_t j)
{
    const ZdDraw *a = &rec.d[i], *b = &rec.d[j];
    return rec.m[i] == rec.m[j] && rec.t[i] == rec.t[j] && a->prim == b->prim && a->tex0 == b->tex0 && a->clamp == b->clamp && a->alpha == b->alpha && a->test == b->test && a->kind == b->kind && a->base == b->base && a->bones == b->bones &&
        a->bone[0] == b->bone[0] && a->bone[1] == b->bone[1] && a->one_side == b->one_side && a->flat == b->flat && a->lines == b->lines && (rec.m[i] || !memcmp(a->hdr, b->hdr, 32));
}
static void rec_unpack(uint32_t a, uint32_t num, uint32_t whole, int m, const uint8_t *s)      /* whole: quadwords as they are */
{
    uint32_t cl = vif.cl, wl = vif.wl;
    if (a < 0x40) {
        if (!whole || a + num > 0x40 || rec.nc == RC || s < hle_ram || s >= hle_ram + hle_ram_end) { rec_bad(); return; }
        Const c = {(uint32_t)(s - hle_ram), a, num};
        rec.c[rec.nc++] = c;
        if (a < 0x1D || a + num > 0x22) rec.far = 1;
    } else if (cl == wl && !m && !vif.mode) rec_mem(a, num, whole && s >= hle_ram && s < hle_ram + hle_ram_end ? (uint32_t)(s - hle_ram) : 0);
    else {                                               /* some words of every cl-th place: the others must be the list's own already */
        if (vif.mode || wl != 1 || !cl || (m && (!rec.mask_set || ((vif.mask ^ vif.mask >> 1) & 0x55555555u)))) { rec_bad(); return; }
        for (uint32_t i = 0; i < num; i++) { rec_reads(a + i * cl, 1); rec.src[(a + i * cl) & 1023] = 0; }
    }
}
/* A new model is not drawn batch by batch while it is written down, but once at the end, as in every frame after: where a building breaks there are two hundred of them
 * in one frame, with 1,200 batches. If it turns out that it cannot be kept, or something comes that has its place among the draws, those so far are drawn as they came. */
static int hold = 1;
static void constants_were(void) { if (rec.nc) { K = rec.was.k; ROWS(0, 64); const_gen++; } }
static void held_out(void)
{
    static ZdConst now;
    const uint8_t was_at = zd_at;
    uint32_t c = 0;
    if (preparing) return;
    holding = 0;
    if (!rec.nb) return;
    now = K;
    constants_were();
    for (uint32_t b = 0; b < rec.nb; b++) {
        ZdDraw d = rec.d[b];
        for (; c < rec.after[b]; c++) { memcpy(K.m[rec.c[c].at], hle_ram + rec.c[c].a, 16 * rec.c[c].n); ROWS(rec.c[c].at, rec.c[c].n); const_gen++; }
        d.k = &K; d.const_gen = const_gen;
        if (!aside || elsewhere(&d)) zd_be_draw(&d, rec.v + rec.v0[b], rec.i + rec.i0[b]);      /* all of them are of the picture */
    }
    if (rec.nc) { K = now; ROWS(0, 64); const_gen++; }
    zd_at = was_at;
}
static void rec_begin(int moves)                         /* moves: its texture changes, as in a film */
{
    tail_put();
    recording = 1; rec.bad = 0; rec.serial++;
    rec.nb = rec.nv = rec.ni = rec.nc = rec.nm = rec.mat = rec.mask_set = rec.far = 0;
    rec.tops = vif.tops; rec.dbf = vif.dbf;
    rec.moves = moves; rec.from = rec.tex[0] = rec.tex[1] = 0;
    if (vif.mode || vif.cl != 1 || vif.wl != 1) rec.bad = 4;
    holding = hold && !rec.bad;
    if (holding) { rec.was.k = K; for (int r = 0; r < NKEPT; r++) rec.was.r[r] = gr[KEPT[r]]; }
}
/* A megabyte a frame is a lot to read. Of 5,912 changes of models that were there in the last frame too, 5,911 came in the frame after they were written down, one after
 * more than 32, in 1.9 million looks; those after a gap are always looked for. So from the ninth frame on one is looked at in every fourth. A change would be seen up to three frames late; what is drawn is a
 * copy, never something half written. */
enum { YOUNG = 8 };
static int due(const void *model, uint32_t f)
{
    const Model *m = model;
    return f - m->since <= YOUNG || !((f + (uint32_t)(m - models)) & (m->c.split == 1 ? 1 : 3));      /* of a quarter every second time */
}
static uint32_t turn(uint32_t (*of)(const void *), const void *what, uint32_t f)      /* which quarter */
{
    return (of == contents && f - ((const Model *)what)->since > YOUNG ? f >> 1 : f) & 3;
}
static uint32_t size_of(uint32_t (*of)(const void *), const void *what)
{
    if (of == sent_hash) return ((const Sent *)what)->n;
    const Model *m = what;
    uint32_t n = 0;
    for (const struct Range *t = refs + m->ref, *e = t + m->nref; t < e; t++) n += t->n;
    return n;
}
static uint32_t part_of(uint32_t (*of)(const void *), const void *what, uint32_t which)
{
    if (of == sent_hash) return hash_part(((const Sent *)what)->p, ((const Sent *)what)->n, which, 1);
    const Model *m = what;
    uint32_t h = 1;
    for (const struct Range *t = refs + m->ref, *e = t + m->nref; t < e; t++) h = hash_part(qmem(t->a), t->n, which, h);
    return h;
}
static uint32_t contents(const void *what)
{
    const Model *m = what;
    uint32_t h = 0;
    for (const struct Range *t = refs + m->ref, *e = t + m->nref; t < e; t++) h = (h << 7 | h >> 25) ^ hash(qmem(t->a), t->n);
    return h;
}
static int leave_out(Model *m)                           /* what is read anew each time does not count for "the same as before" */
{
    static struct Range t[2][LREF + 2 * (RC + RM + RT)];
    uint32_t n = m->nref, w = 0, nt = 0;
    static Const tex[RT];
    for (uint32_t b = 0; b < rec.nb + 2 && rec.moves; b++) {
        const uint32_t a = b < rec.nb ? rec.t[b] : rec.tex[b - rec.nb];
        uint32_t i = 0;
        while (i < nt && tex[i].a != a) i++;
        if (!a || i < nt) continue;
        if (nt == RT) return 0;
        tex[nt].a = a; tex[nt].at = 0; tex[nt++].n = 1;
    }
    memcpy(t[0], refs + m->ref, n * sizeof *refs);
    for (uint32_t k = 0; k < rec.nc + rec.nm + nt; k++, w ^= 1) {
        const Const *c = k < rec.nc ? &rec.c[k] : k < rec.nc + rec.nm ? &rec.mats[k - rec.nc] : &tex[k - rec.nc - rec.nm];
        uint32_t a = c->a, e = a + 16 * c->n, o = 0;
        for (uint32_t i = 0; i < n; i++) {
            struct Range x = t[w][i], *to = t[w ^ 1];
            if (o + 2 > sizeof t[0] / sizeof *t[0]) return 0;
            if (x.a >= e || x.a + x.n <= a) { to[o++] = x; continue; }
            if (x.a < a) { to[o].a = x.a; to[o++].n = a - x.a; }
            if (x.a + x.n > e) { to[o].a = e; to[o++].n = x.a + x.n - e; }
        }
        n = o;
    }
    if (m->ref + m->nref == filling * REFS + shelf[filling].refs) shelf[filling].refs -= m->nref;       /* in the place of those before */
    if (shelf[filling].refs + n > REFS) { models_full = 1; return 0; }
    m->ref = filling * REFS + shelf[filling].refs; m->nref = n; shelf[filling].refs += n;
    memcpy(refs + m->ref, t[w], n * sizeof *refs);
    m->h = m->c.h = contents(m); m->c.done = frame_no; m->c.same = m->c.split = 0;
    return 1;
}
/* Shiny metal comes strip by strip, each twice: the strip, then its reflection, blended. In that order nothing goes together, and a robot's part is up to 83 draws of five
 * corners. But if every strip covers what is behind it, all strips may come first and the reflections after them: what is hidden in the end is so by its depth, and a
 * reflection only passes where its own strip is seen. So few are left as there are textures. Strips are sent as blended, too; they cover if the alpha of all colours is 127
 * or 128 (1), or 0 where the alpha test leaves them out, and the model's is 128, constant 39, which model() looks at each time: what fades away is drawn batch by batch. --shiny 0: as it comes */
int zd_no_shiny;
static int covers(const ZdDraw *d)                       /* but for the model's alpha */
{
    uint32_t c[256], n, psm = d->tex0 >> 20 & 63;
    if (d->kind >= ZD_ENV_POS || d->flat || d->is_float || !(d->test >> 16 & 1) || (d->zbuf >> 32 & 1)) return 0;
    if (!(d->prim & 0x40)) return 1;
    if ((d->alpha & 0xFF) != 0x44) return 0;             /* (colour - picture) * alpha + picture */
    if (!(d->prim & 0x10) || !(d->tex0 >> 34 & 1)) return 1;                                      /* no texture, or its alpha is not used */
    if (psm != 0x13 && psm != 0x14) return 0;
    if (preparing) return 1;                             /* supposed to be solid: fits() looks at it */
    n = zd_palette(d->tex0, c);
    const uint32_t least = (d->test & 15) == 11 ? d->test >> 4 & 255 : 0;        /* drawn only if at least so much */
    for (uint32_t i = 0; i < n; i++) if (c[i] >> 24 != 128 && c[i] >> 24 != 127 && (c[i] >> 24 || !least)) return 0;
    return n != 0;
}
static int second_pass(uint32_t b) { return rec.d[b].kind == ZD_ENV_POS || rec.d[b].kind == ZD_ENV_NORMAL; }
static int fits(const Model *m);
static int shiny(uint16_t *order)                        /* 1: the batches may be drawn in this order */
{
    static uint8_t is[RB];
    uint32_t n = 0, second = 0;
    if (zd_no_shiny) return 0;
    for (uint32_t b = 0; b < rec.nb; b++) {
        const ZdDraw *d = &rec.d[b];
        uint32_t c = 0;
        while (c < b && c < 16 && rec.d[b - 1 - c].tex0 != d->tex0) c++;      /* the same texture as one just before it: the same answer */
        is[b] = d->kind == ZD_ENV_POS || d->kind == ZD_ENV_NORMAL ? 2 : c < b && c < 16 && is[b - 1 - c] == 1 && rec.d[b - 1 - c].prim == d->prim && rec.d[b - 1 - c].alpha == d->alpha && rec.d[b - 1 - c].test == d->test && !d->flat ? 1 : (uint8_t)covers(d);
        if (!is[b] || rec.after[b] != rec.nc) return 0;      /* constants set in between */
        second += is[b] == 2;
    }
    if (!second) return 0;
    for (int k = 1; k < 3; k++) for (uint32_t b = 0; b < rec.nb; b++) if (is[b] == k) order[n++] = (uint16_t)b;
    return 1;
}
static uint32_t number_of(uint32_t a, uint32_t fam) { return ((a >> 4) ^ fam << 20) * 0x9E3779B1u >> 20; }
static void put_on(const Model *m)                       /* the shelf being filled */
{
    uint8_t *const s = &stands[m - models];
    if (*s) shelf[*s - 1].models--;
    *s = (uint8_t)(1 + filling); shelf[filling].models++;
}
static void empty(uint32_t k, int wait)
{
    tail_put();
    for (uint32_t i = 0; i < NMODEL && shelf[k].models; i++) if (stands[i] == 1 + k) {
        uint16_t *p = &first_of[number_of(models[i].a, models[i].family)];
        while (*p != 1 + i) p = &next_of[*p - 1];
        *p = next_of[i];
        if (models[i].guess) waiting -= models[i].n;
        models[i].guess = 0; models[i].a = 0; stands[i] = 0; places_free[nfree++] = (uint16_t)i;
        shelf[k].models--;
    }
    memset(&shelf[k], 0, sizeof shelf[k]);
    zd_be_alloc_reset(k, wait);
}
static int is_empty(uint32_t k) { return !shelf[k].models && !shelf[k].groups && !shelf[k].refs && !shelf[k].consts; }
static uint32_t bytes_on[ZD_SHELVES];
static int room(uint32_t nm, uint32_t ng, uint32_t nr, uint32_t nc, uint32_t nb)      /* 1: the shelf being filled has it, or the next, which then is */
{
    for (int k = 0; k < 2; k++) {
        const uint32_t next = (filling + 1) % ZD_SHELVES;
        if (shelf[filling].models + nm <= OF_ONE && shelf[filling].groups + ng <= GROUPS && shelf[filling].refs + nr <= REFS && shelf[filling].consts + nc <= CONSTS && bytes_on[filling] + nb <= ZD_SHELF_BYTES) { bytes_on[filling] += nb; return 1; }
        if (k) return 0;                                 /* more than a shelf holds */
        if (!is_empty(next)) { if (shelf[next].used + SAFE >= frame_no) break; empty(next, 0); }
        filling = next; bytes_on[next] = 0; shelf[next].used = frame_no;
    }
    models_full = 1;                                     /* hundreds of new ones in one frame, more than once: until the next frame nothing is kept */
    return 0;
}
static void shelves(void)                                /* a new frame */
{
    if (!models_ready) { models_ready = 1; for (uint32_t i = NMODEL; i-- > 0;) places_free[nfree++] = (uint16_t)i; }
    if (models_full) {
        ahead_end();
        njobs[0] = njobs[1] = njobs_out[0] = njobs_out[1] = 0;
        for (uint32_t k = 0; k < ZD_SHELVES; k++) empty(k, !k);
        bytes_on[filling] = 0; models_full = 0; zd_stats.forgot++;
    }
    emptied = ZD_SHELVES;
    for (uint32_t k = 1; k < ZD_SHELVES; k++) {          /* the next one at once; those after it if they are not needed any more, as in another place: one a frame */
        const uint32_t n = (filling + k) % ZD_SHELVES;
        if (is_empty(n)) continue;
        if (shelf[n].used + (k == 1 ? SAFE : LONG_AGO) < frame_no) empty(n, 0);
        else if (k == 1) emptied = n;
        break;
    }
}
static void rec_end(Model *m)
{
    static uint16_t in[RB], first[RB];                   /* a batch's group, a group's first batch */
    recording = 0;
    zd_stats.new_batches += rec.nb;
    for (int r = 0; r < 256 && !rec.bad; r++) if (rec.reg[r] == rec.serial && !memchr(KEPT, r, NKEPT)) rec.bad = 5;
    if (vif.mode || part.need) rec.bad = 4;
    m->state = 2;
    if (rec.bad) { zd_stats.refused++; return; }
    uint32_t bytes = 0;
    for (uint32_t b = 0; b < rec.nb; b++) bytes += (uint32_t)sizeof(ZdVertI) * rec.d[b].nverts + 2 * rec.d[b].nidx + 16;
    if (!room(0, rec.nb, m->nref + 2 * (rec.nc + rec.nm + RT), rec.nc, bytes)) { if (models_full) m->state = 0; return; }
    if (stands[m - models] != 1 + filling) {             /* another one, since its list was measured */
        memcpy(refs + filling * REFS + shelf[filling].refs, refs + m->ref, m->nref * sizeof *refs);
        m->ref = filling * REFS + shelf[filling].refs; shelf[filling].refs += m->nref;
        put_on(m);
    }
    static uint16_t order[RB];
    m->shiny = (uint8_t)shiny(order);
    if (m->shiny && rec.moves) { rec.moves = 0; memset(rec.t, 0, rec.nb * sizeof *rec.t); }      /* another texture may let through what is behind it: then all is as it was written down */
    m->con = filling * CONSTS + shelf[filling].consts; m->ncon = rec.nc; m->mask = vif.mask; m->mask_set = (uint8_t)rec.mask_set;
    memcpy(consts + m->con, rec.c, rec.nc * sizeof *rec.c); shelf[filling].consts += rec.nc;
    if ((rec.nc || rec.nm || rec.moves) && !leave_out(m)) { m->state = 0; return; }
    m->first = filling * GROUPS + shelf[filling].groups; m->n = 0;
    /* Solid ones may go to any group, the depth sorts them. What is blended, and the second passes of shiny things, which use what the
     * first has written, stay behind the batch they followed. */
    uint32_t ng = 0;
    for (uint32_t o = 0; o < rec.nb; o++) {
        const uint32_t b = m->shiny ? order[o] : o;
        uint32_t g = !(rec.d[b].prim & 0x40) || !b ? 0 : in[b - 1];
        if (m->shiny && !(b && second_pass(b) && second_pass(b - 1))) g = 0;      /* two reflections on the same strip stay one after the other */
        while (g < ng && (rec.k[first[g]] != rec.k[b] || rec.own[first[g]] != rec.own[b] || !same_group(first[g], b))) g++;
        if (g == ng) first[ng++] = (uint16_t)b;
        in[b] = (uint16_t)g;
    }
    for (uint32_t k = 0; k < ng; k++) {
        uint32_t nv = 0, ni = 0, b = first[k];
        for (uint32_t c = b; c < rec.nb; c++) if (in[c] == k) { nv += rec.d[c].nverts; ni += rec.d[c].nidx; }
        ZdVertI *v = zd_be_alloc(filling, (uint32_t)sizeof *v * nv + 2 * ni);
        if (!v) { models_full = 1; m->state = 0; return; }
        uint16_t *o = (uint16_t *)(void *)(v + nv);
        Group *g = &groups[filling * GROUPS + shelf[filling].groups++];
        const ZdDraw *d = &rec.d[b];
        g->r[0] = d->tex0; g->r[1] = d->clamp; g->r[2] = d->alpha; g->r[3] = d->test; g->prim = d->prim;
        memcpy(g->hdr, d->hdr, sizeof g->hdr);
        g->kind = d->kind; g->base = d->base; g->bones = d->bones; memcpy(g->bone, d->bone, 2); g->fixed4 = d->fixed4; g->one_side = d->one_side; g->lines = d->lines; g->flat = d->flat; g->moves = rec.t[b] != 0;
        if (g->moves) g->r[0] = rec.t[b];
        g->v = v; g->i = o; g->nverts = nv; g->nidx = ni; g->nk = (uint8_t)rec.k[b]; g->own = (uint8_t)rec.own[b]; g->mat = rec.m[b];
        nv = 0;
        int lo[3] = {32767, 32767, 32767}, hi[3] = {-32768, -32768, -32768};
        for (uint32_t c = b; c < rec.nb; c++) if (in[c] == k) {
            for (uint32_t i = 0; i < rec.d[c].nverts; i++) for (int j = 0; j < 3; j++) { int p = rec.v[rec.v0[c] + i].p[j]; if (p < lo[j]) lo[j] = p; if (p > hi[j]) hi[j] = p; }
            memcpy(v + nv, rec.v + rec.v0[c], sizeof *v * rec.d[c].nverts);
            for (uint32_t i = 0; i < rec.d[c].nidx; i++) *o++ = (uint16_t)(rec.i[rec.i0[c] + i] + nv);
            nv += rec.d[c].nverts;
        }
        uv_reach(v, nv, g->uv_to);
        for (int j = 0; j < 3; j++) { g->box[j] = (float)(lo[j] + hi[j]) / 2; g->box[3 + j] = (float)(hi[j] - lo[j]) / 2; }
        m->n++;
    }
    m->state = 1;
    zd_stats.moving += rec.moves != 0;
    m->dbf = (uint8_t)(vif.dbf ^ rec.dbf); m->cl = (uint8_t)vif.cl; m->wl = (uint8_t)vif.wl; m->skip = (uint8_t)skip;
    for (int k = 0; k < 2; k++) {
        uint32_t t = k ? vif.base + (rec.dbf ? 0 : vif.ofst) : rec.tops;
        m->wrote[k] = 0; m->mat[k] = 0;
        for (uint32_t i = 0, a = material(t); a && i < rec.nm; i++) if (rec.mats[i].a == a) m->mat[k] = a;
        for (uint32_t i = 0; i < 5; i++) if (rec.mem[(t + i) & 1023] == rec.serial) { m->wrote[k] |= (uint8_t)(1 << i); m->head[k][i] = vum[(t + i) & 1023]; }
    }
    m->regs_set = 0;
    for (int r = 0; r < NKEPT; r++) if (rec.reg[KEPT[r]] == rec.serial) { m->regs_set |= (uint8_t)(1 << r); m->regs[r] = gr[KEPT[r]]; }
    for (int r = 0; r < 2; r++) m->tex[r] = rec.moves && (m->regs_set >> r & 1) ? rec.tex[r] : 0;
    zd_stats.recorded++;
}
static void set_const(const Const *c)
{
    memcpy(&vum[c->at], hle_ram + c->a, 16 * c->n);
    memcpy(K.m[c->at], hle_ram + c->a, 16 * c->n); ROWS(c->at, c->n);
    const_gen++;
}
/* Which models come next? Those that came next in the frame before. A line from the memory takes 350 ns, and 100 if several are asked for ahead; a model
 * needs a dozen, from four places, each known only from the one before. So it is asked for in three steps, while the ones before it are drawn */
static void coming(const Model *m)
{
    static uint16_t order[2][NMODEL];
    static uint32_t n[2], f, at;
    const uint32_t k = frame_no & 1, id = (uint32_t)(m - models);
    if (f != frame_no) { f = frame_no; n[k] = at = 0; }
    if (n[k] < NMODEL) order[k][n[k]++] = (uint16_t)id;
    const uint16_t *was = order[k ^ 1];
    const uint32_t e = n[k ^ 1];
    for (uint32_t j = 0; j < 16 && at + j < e; j++) if (was[at + j] == id) { at += j + 1; break; }      /* some have gone since; a new one is not found, and nothing moves */
    if (at + 2 < e) { const char *p = (const char *)&models[was[at + 2]]; __builtin_prefetch(p); __builtin_prefetch(p + 32); __builtin_prefetch(p + 64); }
    if (at + 1 < e) {
        const Model *o = &models[was[at + 1]];
        const char *p = (const char *)&groups[o->first];
        for (uint32_t i = 0; i < 128 * (o->n < 2 ? o->n : 2); i += 32) __builtin_prefetch(p + i);
        if (o->ncon) __builtin_prefetch(&consts[o->con]);
        if (o->regs_set) { __builtin_prefetch(o->regs); __builtin_prefetch(o->regs + 4); }
        for (int j = 0; j < 2; j++) if (o->wrote[j]) { __builtin_prefetch(o->head[j]); __builtin_prefetch(o->head[j] + 2); __builtin_prefetch(o->head[j] + 4); }
    }
    if (at < e) {
        const Model *o = &models[was[at]];
        for (uint32_t i = 0; i < o->ncon && i < 4; i++) { const Const *c = &consts[o->con + i]; for (uint32_t b = 0; b < 16 * c->n && b < 128; b += 32) __builtin_prefetch(hle_ram + c->a + b); }
        for (uint32_t i = 0; i < o->n && i < 2; i++) if (groups[o->first + i].mat) __builtin_prefetch(hle_ram + groups[o->first + i].mat);
    }
}
/* What a model leaves in the VU's memory is up to ten quadwords, from lines no cache has, and mostly the next model writes over them unread. So they are put there
 * when something looks: tail_put() comes before all that reads or writes there from 0x40 on */
static struct { const Model *m; uint32_t at[2]; } tail;
static void tail_put(void)
{
    const Model *m = tail.m;
    if (!m) return;
    tail.m = NULL;
    for (int k = 0; k < 2; k++) for (uint32_t i = 0, t = tail.at[k]; i < 5; i++) if (m->wrote[k] >> i & 1) {
        if (i < 2 && m->mat[k]) memcpy(&vum[(t + i) & 1023], hle_ram + m->mat[k] + 16 * i, 16); else vum[(t + i) & 1023] = m->head[k][i];
        if (((t + i) & 1023) < 0x40) k_old = 1;
    }
}
static void tail_is(const Model *m, uint32_t a, uint32_t b)
{
    const Model *o = tail.m;
    if (o) {
        const int turned = tail.at[0] == b && tail.at[1] == a;
        if ((!turned && (tail.at[0] != a || tail.at[1] != b)) || (o->wrote[0] & ~m->wrote[turned]) || (o->wrote[1] & ~m->wrote[!turned])) tail_put();
    }
    tail.m = m; tail.at[0] = a; tail.at[1] = b;
    if (a < 0x40 || b < 0x40) tail_put();                /* constants: not here */
}
static void replay(const Model *m)
{
    uint32_t nk = 0;
    coming(m);
    ZdDraw d;
    memset(&d, 0, sizeof d);
    const int clip = clips(main_prog), tint = kind_of(main_prog);
    d.fixed = 1; d.k = &K; d.to_clip = (uint8_t)clip;
    for (const Group *g = groups + m->first; g < groups + m->first + m->n; g++) {
        for (uint32_t i = 0; i < sizeof *g; i += 32) __builtin_prefetch((const char *)(g + 2) + i);      /* the Vita fetches nothing ahead by itself */
        memcpy(d.hdr, g->mat ? (const void *)(hle_ram + g->mat) : g->hdr, sizeof g->hdr);
        d.kind = g->kind; d.base = g->base; d.bones = g->bones; memcpy(d.bone, g->bone, 2);
        if (g->base == ZD_TINT || g->base == ZD_TINT_POINT) { d.base = (uint8_t)tint; if (g->kind == g->base) d.kind = (uint8_t)tint; } d.fixed4 = g->fixed4; d.cull = g->one_side && clip; d.lines = g->lines; d.flat = g->flat; memcpy(d.uv_to, g->uv_to, sizeof d.uv_to);
        d.nverts = g->nverts; d.nidx = g->nidx;
        while (nk < g->nk) set_const(&consts[m->con + nk++]);
        for (int r = g->prim >> 9 & 1; r < NKEPT; r += 2) if (g->own >> r & 1) gr[KEPT[r]] = g->r[r / 2];
        if (g->moves) memcpy(&gr[6 + (g->prim >> 9 & 1)], hle_ram + g->r[0], 8);
        int seen = state(&d, g->prim);
        d.k = &K; d.const_gen = const_gen;
        d.box = d.bones ? NULL : g->box;
        if (d.flat) memcpy(d.flat_c, K.m[0x1C], 16);
        if (seen) zd_be_draw(&d, g->v, g->i);
        zd_at = ZD_AT_REPLAY;
    }
    while (nk < m->ncon) set_const(&consts[m->con + nk++]);
    if (m->mask_set) vif.mask = m->mask;
    for (int r = 0; r < NKEPT; r++) if (m->regs_set >> r & 1) gr[KEPT[r]] = m->regs[r];
    for (int r = 0; r < 2; r++) if (m->tex[r]) memcpy(&gr[6 + r], hle_ram + m->tex[r], 8);
    tail_is(m, vif.tops, vif.base + (vif.dbf ? 0 : vif.ofst));
    vif.dbf ^= m->dbf; vif.tops = vif.base + (vif.dbf ? vif.ofst : 0);
    vif.cl = m->cl; vif.wl = m->wl; skip = m->skip;
    last_n = 0;
    zd_stats.models++; zd_stats.groups += m->n;
}
static void rec_draws(const Model *m)                    /* what was held back, at the end of its list */
{
    if (m->state != 1) { held_out(); return; }
    holding = 0;
    constants_were();
    for (int r = 0; r < NKEPT; r++) gr[KEPT[r]] = rec.was.r[r];
    vif.dbf = rec.dbf; vif.tops = rec.tops;
    zd_at = ZD_AT_REPLAY;
    replay(m);
    zd_at = ZD_AT_TAGS;
}
static int by_address(const void *a, const void *b)
{
    uint32_t x = ((const struct Range *)a)->a, y = ((const struct Range *)b)->a;
    return x < y ? -1 : x > y;
}
static uint32_t list_len(uint32_t a, Model *m)           /* of the list to its return, and what it refers to; 0: it is of another kind */
{
    static struct Range t[LREF];
    uint32_t k = 0, at = a, id;
    do {
        const uint32_t *w = qmem(at);
        if (!w || at - a > (1u << 20)) return 0;
        uint32_t n = w[0] & 0xFFFF;
        id = w[0] >> 28 & 7;
        at += 16;
        if (id == 3) {
            if (k == LREF || !n || !qmem(w[1]) || !qmem(w[1] + 16 * n - 16)) return 0;
            t[k].a = w[1]; t[k++].n = 16 * n;
        } else if (id == 1 || id == 6) at += 16 * n;
        else return 0;
    } while (id != 6);
    if (!qmem(at - 16) || k == LREF) return 0;
    t[k].a = a; t[k++].n = at - a;
    qsort(t, k, sizeof *t, by_address);
    uint32_t o = 0;
    for (uint32_t i = 0; i < k; i++) {                   /* one range where they touch: many batches use the same colours */
        if (o && t[i].a <= t[o - 1].a + t[o - 1].n) { if (t[i].a + t[i].n > t[o - 1].a + t[o - 1].n) t[o - 1].n = t[i].a + t[i].n - t[o - 1].a; }
        else t[o++] = t[i];
    }
    if (!room(stands[m - models] != 1 + filling, 0, o, 0, 0)) return 0;
    put_on(m);
    m->ref = filling * REFS + shelf[filling].refs; m->nref = o; shelf[filling].refs += o;
    memcpy(refs + m->ref, t, o * sizeof *t);
    return at - a;
}
static Model *model(uint32_t a, int *draw)               /* the called list at a: draw = 1, it is kept and can be drawn; else to be recorded, or NULL */
{
    *draw = 0;
    if (zd_no_models || part.need || models_full) return NULL;
    const uint32_t fam = family(main_prog);
    uint16_t *const from = &first_of[number_of(a, fam)];
    uint32_t i = *from;
    while (i && (models[i - 1].a != a || models[i - 1].family != fam)) i = next_of[i - 1];
    if (!i) {
        if (!nfree || !room(1, 0, 0, 0, 0)) return NULL;
        i = 1 + places_free[--nfree];
        memset(&models[i - 1], 0, sizeof *models);
        models[i - 1].a = a; models[i - 1].family = fam;
        next_of[i - 1] = *from; *from = (uint16_t)i;
        put_on(&models[i - 1]);
    }
    Model *m = &models[i - 1];
    if (m->tries > 20) return NULL;                      /* it changes all the time */
    shelf[stands[i - 1] - 1].used = frame_no;
    if (m->state) {
        uint32_t f = frame_no;
        if (m->c.done + 1 == f && m->state == 1 && !due(m, f)) { job(f, &m->c, contents, m); m->c.done = f; zd_stats.trusted++; }     /* c.h is still its h */
        if (m->shiny && K.m[0x39][3] != 128) return NULL;
        const int guess = m->guess, same = check(&m->c, contents, m) == m->h;
        if (guess) { m->guess = 0; waiting -= m->n; m->since = frame_no; }
        if (guess && same && !fits(m)) zd_stats.misfit++;
        else if (same) {
            zd_stats.used += guess != 0;
            if (stands[i - 1] != 1 + emptied || moved_in == f) { *draw = m->state == 1; return *draw ? m : NULL; }
            moved_in = f; zd_stats.moved++;              /* it is written down again, on another shelf */
        } else if (!guess) m->tries++;
    }
    m->state = 0;
    m->since = frame_no;
    m->len = list_len(a, m);
    if (!m->len) { if (!models_full) m->tries = 255; return NULL; }
    m->h = m->c.h = contents(m); m->c.done = frame_no; m->c.same = m->c.split = 0;
    return m;
}
static void send(int ch, uint32_t a, uint32_t n)
{
    const uint32_t *p = qmem(a);
    if (!p || !n) return;
    zd_at = ZD_AT_LISTS;
    if (ch == 1) vif_words(p, 4 * n);
    else gif(&gif3, (const uint8_t *)p, n);
    zd_at = ZD_AT_TAGS;
}
/* Smoke is sent as single sprites, up to 240 one behind the other: 0x150 bytes each, the same ten commands, and their corners somewhere
 * else. Where all but the matrix and the corners are the same as in the one before (and word 7, a number no program reads; 24 and 25, which this one does not), they go to the back end together. The first and
 * the last two are read as everything else is: they leave the VU's memory and the registers as all of them would. */
#include "zoe_prepare.h"
enum { SPRITE = ZOE_SPRITE };
static uint32_t sprite_at;                               /* the one read last */
static uint32_t run_end;                                 /* packets that lie elsewhere (ZOE_ELSEWHERE): there they end */
static uint32_t whole;                                   /* the last that was not in the short form (zoe_effects.c) */
static void fill_in(uint32_t *w)                         /* a short one is made whole, from that */
{
    const uint32_t *f = qmem(whole), v = w[1];
    memcpy(w, f, 32); memcpy(w + 24, f + 24, SPRITE - 96); w[77] = v;
}
static int is_sprite(const uint32_t *w)
{
    static const struct { uint8_t at; uint32_t is; } T[] = {{0, 0x10000012}, {2, 0x01000101}, {3, 0x6C060000}, {28, 0}, {29, 0}, {30, 0}, {31, 0x6C010008}, {36, 0x14000015}, {37, 0x14000000}, {38, 0}, {39, 0x6C038002},
        {40, 2}, {41, 5}, {52, 0}, {53, 0}, {54, 0}, {55, 0x6C0580F0}, {76, 0x30000006}, {78, 0}, {79, 0x6C0680F5}, {80, 0x10000000}, {82, 0x13000000}, {83, 0x17000000}};
    for (uint32_t i = 0; i < sizeof T / sizeof *T; i++) if (w[T[i].at] != T[i].is) return 0;
    return !(w[35] & 0x8000) && (w[49] >> 15 & 7) == 6;      /* a line between two points is sent just the same (the guide to a place on the map) */
}
/* The kind of a sprite that the back end can take without batch(), or -1. Fire on walls is ZD_FLAT, smoke ZD_FLAT_CLIP; the first is also what clears a buffer or a part of the
 * picture: elsewhere() looks at the matrix of those, and the ones without a texture may be the bars of a scene */
static int quick_kind(const uint32_t *f)
{
    const int kind = kind_of(f[4] & 0x7FF);
    if (kind == ZD_FLAT) return (f[49] >> 15 & 0x10) && is_picture(gr[0x4C + (f[49] >> 24 & 1)]) ? kind : -1;
    return kind == ZD_FLAT_CLIP ? kind : -1;
}
static uint32_t sprites(uint32_t a)                      /* a run's sprites from a on that are done, 0: read it as usual */
{
    static ZdSprite s[256];
    const uint32_t *w = qmem(a), *f = qmem(whole);
    const int brief = w[0] == ZOE_SHORT;
    if (!zd_be_sprites || zd_no_models || recording || part.need || vif.mode || !is_sprite(brief ? f : w)) return 0;
    int next = sprite_at + SPRITE == a;
    sprite_at = a;
    if (!next || !qmem(a - SPRITE) || last.kind != quick_kind(brief ? f : w)) return 0;
    if (!brief) f = qmem(a - SPRITE);
    uint32_t n = 0, k = 0;
    for (; n < 256 + 2; n++, w += SPRITE / 4) {
        if (a + n * SPRITE == run_end || !qmem(a + n * SPRITE + SPRITE - 16)) break;
        uint32_t at = w[1];
        for (int i = 0; i < 96; i += 32) __builtin_prefetch((const char *)w + 2 * SPRITE + i);
        if (w[0] != ZOE_SHORT) {
            for (int i = 96; i < SPRITE; i += 32) __builtin_prefetch((const char *)w + 2 * SPRITE + i);
            if (memcmp(w, f, 28) || w[26] != f[26] || memcmp(w + 28, f + 28, 49 * 4) || memcmp(w + 78, f + 78, 12) || w[82] != f[82] || w[83] != f[83]) break;
            at = w[77]; whole = a + n * SPRITE; f = w;
        }
        const uint32_t *v = qmem(at);
        if (!v || !qmem(at + 80)) break;
        for (int i = 0; i < 128; i += 32) __builtin_prefetch((const char *)v + i);
        if (n < 256) { s[n].m = (const float *)(const void *)(w + 8); s[n].v = (const float *)(const void *)v; }
    }
    if (n < 4) return 0;
    n -= 2;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t adc;
        memcpy(&adc, s[i].v + 23, 4);
        if (!(adc & 0x8000)) s[k++] = s[i];
    }
    ZdDraw d = last;
    d.k = &K; d.nverts = 4; d.nidx = 6; d.lines = 0;
    if (k) zd_be_sprites(&d, s, k, 0);
    if (n & 1) { vif.dbf ^= 1; vif.tops = vif.base + (vif.dbf ? vif.ofst : 0); }       /* three programs each */
    zd_stats.batches += n; zd_stats.verts += 2 * n; zd_stats.tris += 2 * k; zd_stats.sprites += n;
    sprite_at = 0;
    return n;
}
/* Others come one by one, each in a transfer of its own, up to 270 in a frame. One that is as the one before it, with nothing in between, goes
 * straight to the back end; the VU's memory gets what the ways round it would have left there. */
static struct { uint32_t at; int on; } lone;             /* the sprite before, if nothing came after it; on: the back end had it from here */
static int lone_sprite(uint32_t a, const uint32_t *w)    /* 1: done, but for what follows its 0x150 bytes */
{
    const int brief = w[0] == ZOE_SHORT;
    const uint32_t *p = qmem(whole), *f = brief ? p : w, *v = qmem(brief ? w[1] : w[77]);      /* f: where all but the matrix is */
    uint32_t adc, at = brief ? w[1] : w[77];
    if (!zd_be_sprites || zd_no_models || recording || part.need || vif.mode || skip || k_old || !v || !qmem(at + 80) || !qmem(a + SPRITE - 16) || !is_sprite(f)) return 0;
    const int kind = quick_kind(f);
    if (kind < 0) return 0;
    for (int i = 0; i < SPRITE; i += 32) __builtin_prefetch((const char *)w + 0x180 + i);
    const int same = lone.at && last.kind == kind && kind_of(main_prog) == kind
        && (brief ? lone.at + SPRITE == a : !(memcmp(w, p, 28) || w[26] != p[26] || memcmp(w + 28, p + 28, 49 * 4) || memcmp(w + 78, p + 78, 12) || w[82] != p[82] || w[83] != p[83]));
    if (brief && !same) return 0;
    zd_at = ZD_AT_BATCH;
    tail_put();
    memcpy(vum[0].w, f + 4, 96); memcpy(vum[1].w, w + 8, 64); memcpy(K.m[0], vum[0].w, 96);
    memcpy(vum[0x34].w, f + 4, 16); memcpy(K.m[0x34], f + 4, 16);
    ROWS(0, 6); ROWS(0x34, 1); const_gen++;
    vif.dbf ^= 1;                                        /* three programs, the last with the sprite */
    uint32_t top = vif.base + (vif.dbf ? 0 : vif.ofst);
    vif.tops = vif.base + (vif.dbf ? vif.ofst : 0);
    memcpy(vum[top + 2].w, f + 40, 48); memcpy(vum[top + 0xF0].w, f + 56, 80); memcpy(vum[top + 0xF5].w, v, 96);
    memcpy(&adc, v + 23, 4);
    if (!same) {                                         /* with another texture, or after something else: what commands, programs and batch() would have done */
        vif.cl = vif.wl = 1;
        memcpy(vum[8].w, w + 32, 16);
        if (memcmp(K.m[8], w + 32, 16)) { memcpy(K.m[8], w + 32, 16); ROWS(8, 1); }
        memcpy(vum[0x35].w, vum[9].w, 80);
        if (memcmp(K.m[0x35], vum[9].w, 80)) { memcpy(K.m[0x35], vum[9].w, 80); ROWS(0x35, 5); }
        main_prog = w[4] & 0x7FF;
        const Q *tag = packets(top);
        memset(&last, 0, sizeof last);
        last.kind = last.base = (uint8_t)kind; last.is_float = 1; last.to_clip = main_prog == 0x3db;
        memcpy(last.hdr, vum[top].f, 48);
        last_seen = (uint32_t)state(&last, tag->w[1] >> 15 & 0x7FF);
        last_n = 2; lone.on = 0;
        zd_at = ZD_AT_BATCH;
    }
    last.nverts = 4; last.nidx = 6; last.lines = 0; last.k = &K; last.const_gen = const_gen;
    ZdSprite s = {(const float *)(const void *)(w + 8), (const float *)(const void *)v};
    if (!(adc & 0x8000) && last_seen) { zd_be_sprites(&last, &s, 1, lone.on); lone.on = 1; }
    lone.at = a;
    if (!brief) whole = a;
    zd_stats.batches++; zd_stats.verts += 2; zd_stats.tris += 2; zd_stats.sprites++;
    zd_at = ZD_AT_TAGS;
    return 1;
}
/* The sprites that lie elsewhere, one behind the other. Those of an explosion take turns with a few textures, so what each material comes to is found out once in a run,
 * by the first that has it, and kept. The last two are read as always, for what they leave behind. Returns how many are done */
enum { MATS = 32 };
static struct Mat { const uint32_t *f; ZdDraw d; int seen; } mats[MATS];
static void material_on(const struct Mat *m, uint32_t at, uint32_t k)      /* k sprites from `at` on, with the same corners of the texture */
{
    if (!k || !m->seen) return;
    if (memcmp(K.m[0], m->f + 4, 16) || memcmp(&K.m[5][2], m->f + 26, 4)) {
        memcpy(K.m[0], m->f + 4, 16); memcpy(K.m[0x34], m->f + 4, 16); memcpy(&K.m[5][2], m->f + 26, 4);
        ROWS(0, 1); ROWS(5, 1); ROWS(0x34, 1); const_gen++;
    }
    ZdDraw d = m->d;
    d.k = &K; d.const_gen = const_gen;
    const float *const mx = (const float *)(const void *)(zoe_extra + at * SPRITE + 32), *const v = (const float *)(const void *)(zoe_corners + at * 96);
    if (zd_be_run) { zd_be_run(&d, mx, v, k); return; }
    ZdSprite s[128];
    for (uint32_t i = 0; i < k; i++) { s[i].m = mx + i * SPRITE / 4; s[i].v = v + i * 24; }
    zd_be_sprites(&d, s, k, 0);
}
static uint32_t run_of(uint32_t a, uint32_t n)
{
    const uint32_t at = (a - ZOE_EXTRA) / SPRITE;
    if (n < 5 || a < ZOE_EXTRA || a - ZOE_EXTRA >= ZOE_EXTRA_SIZE || !zd_be_sprites || zd_no_models || recording) return 0;
    const ZoeNote *const note = zoe_note + at;           /* nothing else of a sprite is looked at here: four bytes, not seven lines of the cache */
    uint32_t nm = 0, k = 0, i = 0, quick = 0;            /* k: how many before i wait to be handed on */
    uint16_t is[MATS];
    struct Mat *m = NULL;
    for (; i < n - 2; i++) {
        const ZoeNote t = note[i];
        if (k && (!t.like || t.off || k == 128)) { material_on(m, at + i - k, k); k = 0; }
        if (t.mat == ZOE_NO_SPRITE) break;
        if (!m || t.mat != is[m - mats]) {
            uint32_t q = 0;
            while (q < nm && is[q] != t.mat) q++;
            if (q == nm) {                               /* the first with it in this run is a whole packet: a short one follows its like */
                const uint32_t *w = qmem(a + i * SPRITE);
                if (nm == MATS || w[0] == ZOE_SHORT || !is_sprite(w)) break;
                lone.at = 0; lone.on = 0;
                if (!lone_sprite(a + i * SPRITE, w)) break;
                is[nm] = t.mat; mats[nm].f = w; mats[nm].d = last; mats[nm].seen = (int)last_seen; m = &mats[nm++];
                whole = a + i * SPRITE;
                continue;
            }
            m = &mats[q];
        }
        quick++;
        if (!t.off) { k++; zd_stats.tris += 2; }
    }
    if (k) material_on(m, at + i - k, k);
    if (quick & 1) { vif.dbf ^= 1; vif.tops = vif.base + (vif.dbf ? vif.ofst : 0); }
    zd_stats.batches += quick; zd_stats.verts += 2 * quick; zd_stats.sprites += quick;
    lone.at = 0; lone.on = 0; sprite_at = 0;
    for (uint32_t j = i; j > 0 && quick; ) if (*qmem(a + --j * SPRITE) != ZOE_SHORT) { whole = a + j * SPRITE; break; }      /* what a short one that follows is like */
    for (; i >= n - 2 && i < n; i++) {
        uint32_t *w = (uint32_t *)(uintptr_t)qmem(a + i * SPRITE);
        if (w[0] == ZOE_SHORT) fill_in(w); else whole = a + i * SPRITE;
        lone.at = 0;
        if (!lone_sprite(a + i * SPRITE, w)) break;
    }
    lone.at = 0;
    return i;
}
/* Things of an explosion that are more than a sprite: stones, shells, trails. The packet is a sprite's but for the number of corners, and one for each further 48 of them.
 * A hundred stones, many in a list of their own, are one and the same mesh of 60 corners: these are converted once in a frame, all pieces to one draw, and stay where they are for the back end.
 * What the way round the VU would have left in its memory is put there when something else comes (mesh_leave) */
typedef struct { const uint32_t *f, *w, *v; uint32_t n; } Left;      /* a piece: its packet, where its matrix is (NULL: a further piece, f is its tag), its corners */
static Left left[2], left_head;                          /* the last two, the older first: one for each half; f NULL: that half is as it should be. And the last first piece */
enum { MESHES = 256 };
static struct Mesh { const uint32_t *v; uint32_t n, type, nv, ni, pieces, next; ZdVertF *at; uint16_t *ix; } meshes[MESHES];      /* next: 1 + the one with the same number */
static uint16_t mesh_by[256];                            /* 1 + which, by a number made from v */
static uint32_t nmesh, nlook, look_next;                 /* of this frame's lists; the looks only until something else comes */
static struct Look { const uint32_t *f; ZdDraw d; int seen; } looks[8];
static uint8_t mesh_mem[256 << 10] __attribute__((aligned(64)));
static uint32_t mesh_n, mesh_frame;
static void half_of(const Left *l, uint32_t top)
{
    if (l->w) { memcpy(vum[top + 2].w, l->f + 40, 48); memcpy(vum[top + 0xF0].w, l->f + 56, 80); memcpy(vum[top + 0xF5].w, l->v, 48 * l->n); }
    else { memcpy(vum[top + 2].w, l->f + 4, 48); memcpy(vum[top + 0xF0].w, l->v, 48 * l->n); }
}
static void head_of(const Left *l)
{
    memcpy(vum[0].w, l->f + 4, 96); memcpy(vum[1].w, l->w + 8, 64); memcpy(vum[8].w, l->f + 32, 16);
    memcpy(vum[0x35].w, vum[9].w, 80); memcpy(vum[0x34].w, vum[0].w, 16);
}
static void mesh_forget(void) { if (nmesh) memset(mesh_by, 0, sizeof mesh_by); nmesh = 0; }
static void mesh_leave(void)
{
    nlook = 0;
    if (!left[0].f && !left[1].f) return;
    tail_put();
    const uint32_t newer = vif.base + (vif.dbf ? 0 : vif.ofst), older = vif.base + (vif.dbf ? vif.ofst : 0);
    if (left_head.f) { half_of(&left_head, newer); head_of(&left_head); packets(newer); }      /* n is 0 in it: no corners */
    if (left[0].f) half_of(&left[0], older);
    if (left[1].f) half_of(&left[1], newer);
    left[0].f = left[1].f = left_head.f = NULL;
}
static void left_is(const uint32_t *f, const uint32_t *w, const uint32_t *v, uint32_t n) { left[0] = left[1]; left[1] = (Left){f, w, v, n}; }
static const struct Mesh *mesh_of(const uint32_t *f, const uint32_t *v, const uint32_t *more, uint32_t n, uint32_t type)      /* more: the further pieces, or NULL */
{
    uint32_t all = n, pieces = 1;
    for (const uint32_t *q = more; q && q[0] == 0x10000003 && !q[2] && q[3] == 0x6C038002; q = q[20] == 0x10000000 ? q + 24 : NULL) {
        const uint32_t k = q[4], *c = qmem(q[17]);
        if (!k || k > 48 || q[5] || q[13] != f[49] || q[16] != (0x30000000u | 3 * k) || q[18] || q[19] != (0x6C0080F0u | 3 * k << 16) || (q[20] != 0x10000000 && q[20] != 0x20000000) || q[22] != 0x17000000 || q[23]) return NULL;
        if (!c || !qmem(q[17] + 48 * k - 16)) return NULL;
        all += k; pieces++;
    }
    uint16_t *const by = &mesh_by[(uint32_t)(uintptr_t)v * 0x9E3779B1u >> 24];
    for (uint32_t i = *by; i-- > 0; i = meshes[i].next) if (meshes[i].v == v && meshes[i].n == n && meshes[i].type == type && meshes[i].nv == all && meshes[i].pieces == pieces) return &meshes[i];
    if (nmesh == MESHES) return NULL;
    struct Mesh *m = &meshes[nmesh];
    if (mesh_n + all * (sizeof(ZdVertF) + 6) + 64 > sizeof mesh_mem || all > 1000) return NULL;
    ZdVertF *o = m->at = (ZdVertF *)(void *)(mesh_mem + mesh_n);
    uint16_t *ix = m->ix = (uint16_t *)(void *)(o + all);
    m->next = *by; *by = (uint16_t)(nmesh + 1);
    m->v = v; m->n = n; m->type = type; m->nv = all; m->ni = 0; m->pieces = pieces;
    const Q *s = (const Q *)(const void *)v;
    for (uint32_t p = 0, at = 0; p < pieces; p++) {
        uint8_t adc[86];
        if (p) { const uint32_t *q = more + 24 * (p - 1); n = q[4]; s = (const Q *)(const void *)qmem(q[17]); }
        for (uint32_t i = 0; i < 6; i++) __builtin_prefetch((const char *)s + 32 * i);
        for (uint32_t i = 0; i < n; i++, s += 3, o++) {
            __builtin_prefetch((const char *)s + 192); __builtin_prefetch((const char *)s + 224);      /* these lines are in no cache, and the Vita fetches nothing ahead by itself */
            adc[i] = s[2].w[3] >> 15 & 1;
#ifdef __ARM_NEON                                         /* a fourth word goes where the next thing is written */
            vst1q_f32(o->p, vld1q_f32(s[2].f));
            vst1q_f32(o->uv, vld1q_f32(s[0].f));
            uint16x4_t c = vmovn_u32(vreinterpretq_u32_s32(vcvtq_s32_f32(vld1q_f32(s[1].f))));
            vst1_lane_u32((uint32_t *)(void *)o->c, vreinterpret_u32_u8(vmovn_u16(vcombine_u16(c, c))), 0);
#else
            for (int j = 0; j < 3; j++) { o->p[j] = s[2].f[j]; o->uv[j] = s[0].f[j]; }
            for (int j = 0; j < 4; j++) o->c[j] = (uint8_t)(int32_t)s[1].f[j];
#endif
        }
        const uint32_t k = triangles(type, n, adc);
        for (uint32_t i = 0; i < k; i++) *ix++ = (uint16_t)(idx[i] + at);
        m->ni += k; at += n;
    }
    mesh_n = (uint32_t)((uint8_t *)ix - mesh_mem + 63) & ~63u;
    nmesh++;
    return m;
}
static uint32_t mesh(uint32_t a, const uint32_t *w)      /* where the list goes on; 0: it is not done, read it as usual */
{
    static const struct { uint8_t at; uint32_t is; } T[] = {{0, 0x10000012}, {2, 0x01000101}, {3, 0x6C060000}, {28, 0}, {29, 0}, {30, 0}, {31, 0x6C010008}, {36, 0x14000015}, {37, 0x14000000}, {38, 0}, {39, 0x6C038002},
        {41, 5}, {52, 0}, {53, 0}, {54, 0}, {55, 0x6C0580F0}, {78, 0}, {82, 0x13000000}, {83, 0x17000000}};
    const int brief = w[0] == ZOE_SHORT;
    const uint32_t *f = brief ? qmem(whole) : w;
    if (zd_no_models || recording || part.need || vif.mode || skip || k_old || !f) return 0;
    const uint32_t n = f[40], type = f[49] >> 15 & 7;
    if (n < 2 || n > 48 || type == 6 || !type || type == 7 || (f[35] & 0x8000) || (f[80] != 0x10000000 && f[80] != 0x20000000) || f[76] != (0x30000000u | 3 * n) || f[79] != (0x6C0080F5u | 3 * n << 16)) return 0;
    for (uint32_t i = 0; i < sizeof T / sizeof *T; i++) if (f[T[i].at] != T[i].is) return 0;
    const int kind = kind_of(f[4] & 0x7FF);
    const uint32_t va = brief ? w[1] : w[77], *v = qmem(va), *more = brief ? NULL : qmem(f[80] == 0x20000000 ? f[81] : a + SPRITE);      /* the fourth core has put the pieces elsewhere */
    if ((kind != ZD_FLAT && kind != ZD_FLAT_CLIP) || !v || !qmem(va + 48 * n - 16)) return 0;
    if (more && (more[0] != 0x10000003 || more[2] || more[3] != 0x6C038002)) more = NULL;
    if (!more && f[80] == 0x20000000) return 0;
    zd_at = ZD_AT_BATCH;
    const struct Mesh *const m = mesh_of(f, v, more, n, type);
    if (!m) return 0;
    tail_put();
    /* the constants */
    if (memcmp(K.m[0], f + 4, 16) || memcmp(K.m[5], f + 24, 16) || memcmp(K.m[8], f + 32, 16) || memcmp(K.m[0x34], f + 4, 16) || memcmp(K.m[0x35], vum[9].w, 80)) {
        memcpy(K.m[0], f + 4, 16); memcpy(K.m[5], f + 24, 16); memcpy(K.m[8], f + 32, 16); memcpy(K.m[0x34], f + 4, 16); memcpy(K.m[0x35], vum[9].w, 80);
        ROWS(0, 1); ROWS(5, 1); ROWS(8, 1); ROWS(0x34, 6);
    }
    memcpy(K.m[1], w + 8, 64); ROWS(1, 4); const_gen++;
    main_prog = f[4] & 0x7FF;
    /* what the packet says of the look */
    struct Look *l = looks;
    while (l < looks + nlook && (l->f[60] != f[60] || l->f[61] != f[61] || memcmp(l->f + 4, f + 4, 16) || l->f[26] != f[26] || memcmp(l->f + 42, f + 42, 34 * 4))) l++;
    vif.cl = vif.wl = 1;
    const uint32_t top = vif.tops;                       /* three programs, the last with the first piece */
    if (l == looks + nlook) {
        if (nlook == 8) l = &looks[look_next++ & 7]; else nlook++;
        const Left now = {f, w, v, 0};
        half_of(&now, top); head_of(&now);
        const Q *tag = packets(top);
        ZdDraw *d = &l->d;
        memset(d, 0, sizeof *d);
        d->kind = d->base = (uint8_t)kind; d->is_float = 1; d->to_clip = main_prog == 0x3db; d->stays = 1; d->lines = type == 1 || type == 2;
        memcpy(d->hdr, vum[top].f, 48);
        l->seen = state(d, tag->w[1] >> 15 & 0x7FF); l->f = f;
    }
    left_is(f, w, v, n);
    left_head = (Left){f, w, v, 0};
    for (uint32_t p = 1; p < m->pieces; p++) { const uint32_t *q = more + 24 * (p - 1); left_is(q, NULL, qmem(q[17]), q[4]); }
    if (m->pieces & 1) { vif.dbf ^= 1; vif.tops = vif.base + (vif.dbf ? vif.ofst : 0); }
    if (m->ni && l->seen) {
        ZdDraw d = l->d;
        d.nverts = m->nv; d.nidx = m->ni; d.k = &K; d.const_gen = const_gen;
        zd_be_draw(&d, m->at, m->ix);
    }
    last_n = 0; last.is_float = 1; sprite_at = 0; lone.at = 0; lone.on = 0;
    if (!brief) whole = a;
    zd_stats.batches += m->pieces; zd_stats.verts += m->nv; zd_stats.tris += m->ni / 3;
    zd_at = ZD_AT_TAGS;
    return f[80] == 0x20000000 ? more[24 * (m->pieces - 1) - 3] : a + SPRITE + 96 * (m->pieces - 1);
}
static void kick(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr);
void zd_kick(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr)
{
    static uint32_t half, prepared_in;
    const uint32_t frame = zd_be_frame ? zd_be_frame() : (uint32_t)hle_mainloop_iters, h = (chcr >> 2 & 3 ? tadr : madr) >> 20 & 31;
    const int stays = h == 0x1E || h == 0x1F;            /* a list of a frame: what it says and points to is not written again before the next but one */
    if (ch != 1 || qwc || !stays || (chcr >> 2 & 3) != 1 || h != half || frame != mesh_frame) mesh_leave();
    if (ch == 1 && (!stays || h != half || frame != mesh_frame)) mesh_forget();
    if (frame != mesh_frame) { mesh_frame = frame; mesh_n = 0; mesh_forget(); }
    if (ch == 1) half = h;
    kick(ch, chcr, madr, qwc, tadr);
    tail_put();
    if (!stays) { mesh_leave(); mesh_forget(); }
    if (zd_prepare_here && frame_no != prepared_in) {    /* no other threads: as much as the Vita may come to in a frame */
        prepared_in = frame_no;
        zd_find_lists(512 << 10);
        for (int left = zd_prepare_here, n; left > 0 && (n = zd_prepare()) > 0;) left -= n;
    }
}

static void kick(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr)
{
    uint32_t ret[2];
    int asp = 0;
    Model *m = NULL;                                     /* being recorded */
    if (ch == 1 && !(chcr & 1)) return;
    zoe_short_sprites = 1;
    uint32_t half = (chcr >> 2 & 3 ? tadr : madr) >> 20 & 31;
    of_frame = half == 0x1E || half == 0x1F;
    if (ch != 1 || qwc) lone.at = 0;
    send(ch, madr, qwc);
    if ((chcr >> 2 & 3) != 1) { lone.at = 0; return; }
    uint32_t back = 0;                                   /* and there the list goes on */
    run_end = 0;
    uint32_t asked = 0;                                  /* the list is asked for this far ahead of what is read */
    for (int guard = 0; guard < 200000; guard++) {
        if (run_end && tadr == run_end) { tadr = back; run_end = 0; }
        const uint32_t *w = qmem(tadr);
        if (!w) return;
        if (w[0] == ZOE_ELSEWHERE) { mesh_leave(); back = tadr + 16; tadr = w[1]; run_end = tadr + w[2] * SPRITE; lone.at = 0; tadr += run_of(tadr, w[2]) * SPRITE; continue; }
        if (asked - tadr > 320) asked = tadr + 32;
        for (; asked - tadr < 288; asked += 32) __builtin_prefetch((const char *)w + (asked - tadr));
        if (w[0] == ZOE_SHORT || (w[0] == 0x10000012 && w[3] == 0x6C060000 && ch == 1 && !m && (chcr & 0x40))) {
            uint32_t k = (w[0] == ZOE_SHORT || w[40] != 2) && ch == 1 && !m ? mesh(tadr, w) : 0;
            if (k) { tadr = k; continue; }
            const int after = left[0].f || left[1].f;    /* a mesh: a sprite or two fill the halves as well */
            k = after ? 0 : sprites(tadr);
            if (k) { tadr += k * SPRITE; lone.at = 0; continue; }
            if (lone_sprite(tadr, w)) { if (after) { left[0] = left[1]; left[1].f = left_head.f = NULL; } tadr += SPRITE; continue; }
            mesh_leave();
            if (w[0] == ZOE_SHORT) fill_in((uint32_t *)(uintptr_t)w);
            whole = tadr;
            lone.at = tadr; lone.on = 0;
        } else if (tadr - lone.at > SPRITE || (tadr - lone.at == SPRITE && (w[0] != 0x70000000 || w[2] || w[3]))) lone.at = 0;     /* neither its own tags nor the end */
        if (w[0] != 0x70000000 || w[2] || w[3]) mesh_leave();       /* the end of a list says nothing */
        uint32_t n = w[0] & 0xFFFF, a = w[1], data = tadr + 16;
        int end = 0;
        switch (w[0] >> 28 & 7) {
        case 0: data = a; end = 1; break;
        case 1: tadr = data + 16 * n; break;
        case 2: tadr = a; break;
        case 3: case 4:
            data = a; tadr += 16;
            { const char *q = (const char *)qmem(a); if (q) for (uint32_t i = 32; i < 16 * n && i < 256; i += 32) __builtin_prefetch(q + i); }
            break;
        case 5: if (asp < 2) ret[asp++] = data + 16 * n; tadr = a; break;
        case 6: if (asp) tadr = ret[--asp]; else end = 1; break;
        default: end = 1;
        }
        if ((chcr >> 6 & 1) && ch == 1) vif_words(w + 2, 2);
        send(ch, data, n);
        if (m && !asp) { rec_end(m); if (holding) rec_draws(m); m = NULL; }
        else if (ch == 1 && asp == 1 && (w[0] >> 28 & 7) == 5) {
            int draw;
            zd_at = ZD_AT_FIND;
            m = model(a, &draw);
            zd_at = ZD_AT_TAGS;
            if (draw) { zd_at = ZD_AT_REPLAY; replay(m); zd_at = ZD_AT_TAGS; m = NULL; tadr = ret[--asp]; }
            else if (m) rec_begin(m->tries > 2);
        } else if (m && asp > 1) rec_bad();
        if (end || ((w[0] >> 31) && (chcr & 0x80))) return;
    }
}

/* ------------------------------------------------------------------ the vertex programs */
#define MUL(o, m, x, y, z, w) for (int k_ = 0; k_ < 4; k_++) (o)[k_] = (m)[0][k_] * (x) + (m)[1][k_] * (y) + (m)[2][k_] * (z) + (m)[3][k_] * (w)
void zd_alphas(const ZdDraw *d, const void *verts, int *lo, int *hi)
{
    if (d->kind == ZD_ENV_NORMAL) *lo = *hi = 48;
    else if (d->kind == ZD_BEND) *lo = *hi = (int)d->k->m[0x1C][3];
    else if (d->is_float) {
        const ZdVertF *f = verts;
        *lo = 255; *hi = 0;
        for (uint32_t i = 0; i < d->nverts; i++) { if (f[i].c[3] < *lo) *lo = f[i].c[3]; if (f[i].c[3] > *hi) *hi = f[i].c[3]; }
    } else *lo = *hi = d->flat ? (int)d->flat_c[3] : (int)d->k->m[0x39][3];
}
int zd_unseen(const ZdDraw *d, int hi, int amax)
{
    if (!(d->prim & 0x40) || (d->alpha & 0xF0) != 0x40 || (d->pabe & 1) || (hi * amax) >> 7) return 0;      /* (A - B) * As + Cd */
    if (!(d->test >> 16 & 1) || (d->zbuf >> 32 & 1)) return 1;
    if (!(d->test & 1)) return 0;
    uint32_t fn = d->test >> 1 & 7, ref = d->test >> 4 & 255, fail = d->test >> 12 & 3;
    int pass = fn == 1 || (fn == 2 && ref) || fn == 3 || ((fn == 4 || fn == 5) && !ref) || (fn == 7 && ref);
    return !pass && fail != 2;
}
static float lim(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

void zd_vertex(const ZdDraw *d, const void *verts, uint32_t i, ZdOut *o)
{
    const float (*k)[4] = d->k ? (const float (*)[4])d->k->m : NULL;
    float c[4], top;
    o->fog = 255;
    if (d->kind == ZD_SCREEN) {
        const ZdVertF *v = (const ZdVertF *)verts + i;
        o->clip[0] = v->p[0]; o->clip[1] = v->p[1]; o->clip[2] = v->p[2]; o->clip[3] = 1;
        o->s = v->uv[0]; o->t = v->uv[1]; o->q = v->uv[2]; o->fog = d->hdr[0][0];
        for (int j = 0; j < 4; j++) o->c[j] = v->c[j];
        return;
    }
    if (d->is_float) {
        const ZdVertF *v = (const ZdVertF *)verts + i;
        float hz = d->hdr[2][2], q;
        MUL(c, k + 1, v->p[0], v->p[1], v->p[2], 1);
        if (d->kind == ZD_FLAT) {                        /* depth moved by hz; the matrix already ends on the screen */
            c[2] = (c[2] + hz * k[5][2]) / (c[3] + hz) * c[3];
            memcpy(o->clip, c, 16);
        } else {
            c[2] -= hz * k[5][2] / (c[3] + hz);
            for (int j = 0; j < 3; j++) o->clip[j] = c[j] * k[0x3B][j] + k[0x3C][j] * c[3];
            o->clip[3] = c[3];
        }
        q = 1 / c[3];
        o->s = v->uv[0] * q; o->t = v->uv[1] * q; o->q = v->uv[2] * q;
        for (int j = 0; j < 4; j++) o->c[j] = v->c[j];
        return;
    }
    const ZdVertI *v = (const ZdVertI *)verts + i;
    float s = d->fixed4 ? 1 / 16.f : 1, p[3] = {v->p[0] * s, v->p[1] * s, v->p[2] * s}, n[3] = {v->n[0] / 4096.f, v->n[1] / 4096.f, v->n[2] / 4096.f};
    float raw[3] = {p[0], p[1], p[2]}, rawn[3] = {n[0], n[1], n[2]};
    if (d->bones) {
        float w0 = v->w1 / 4096.f, w1 = d->bones == 2 ? v->w2 / 4096.f : 1 - w0, w2 = 1 - w0 - w1, a[4], b[4] = {0};
        MUL(a, k + d->bone[0], raw[0], raw[1], raw[2], 1);
        if (d->bones == 2) MUL(b, k + d->bone[1], raw[0], raw[1], raw[2], 1);
        for (int j = 0; j < 3; j++) p[j] = raw[j] * w0 + a[j] * w1 + b[j] * w2;
        MUL(a, k + d->bone[0], rawn[0], rawn[1], rawn[2], 0);
        if (d->bones == 2) MUL(b, k + d->bone[1], rawn[0], rawn[1], rawn[2], 0);
        for (int j = 0; j < 3; j++) n[j] = rawn[j] * w0 + a[j] * w1 + b[j] * w2;
    }
    MUL(c, k + 1, p[0], p[1], p[2], 1);
    for (int j = 0; j < 3; j++) o->clip[j] = d->to_clip ? c[j] * k[0x3B][j] + k[0x3C][j] * c[3] : c[j];
    o->clip[3] = c[3];
    float q = 1 / c[3], u = v->uv[0] / 4096.f, w = v->uv[1] / 4096.f;
    o->q = q;
    top = k[0x3D][3];
    const float *h0 = d->hdr[0], *h1 = d->hdr[1];
    if (d->base == ZD_LIT) {
        o->fog = (float)(((const uint32_t *)k[8])[3] >> 4 & 255);
        float l[4];
        for (int j = 0; j < 4; j++) { l[j] = k[5][j] * n[0] + k[6][j] * n[1] + k[7][j] * n[2]; if (l[j] < 0) l[j] = 0; }
        for (int j = 0; j < 4; j++) {
            float amb = j < 3 ? k[0x39][j] * h0[j] + h0[3] : k[0x39][3];
            o->c[j] = amb + h1[j] * (k[0x35][j] * l[0] + k[0x36][j] * l[1] + k[0x37][j] * l[2] + k[0x38][j] * l[3]);
        }
    } else {
        for (int j = 0; j < 3; j++) o->c[j] = k[0x39][j] * h0[j] + v->c[j];
        o->c[3] = k[0x39][3];
        if (d->base == ZD_TINT_POINT) {
            float to[3] = {k[5][0] - p[0], k[5][1] - p[1], k[5][2] - p[2]}, dot = to[0] * n[0] + to[1] * n[1] + to[2] * n[2];
            float len = sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
            if (dot > 0 && len > 0) { float f = lim(dot * k[6][1] - dot * k[6][2] / len, 0, 1); for (int j = 0; j < 3; j++) o->c[j] += h1[j] * k[0x35][j] * f; }
        }
        o->fog = lim(c[3] * k[8][3] + k[8][2], k[8][0], k[8][1]);
    }
    for (int j = 0; j < 3; j++) o->c[j] = lim(o->c[j], 0, top);
    if (d->flat) memcpy(o->c, d->flat_c, 16);
    switch (d->kind) {
    case ZD_ENV_POS: {
        float x = raw[0] - k[0x1E][0], y = raw[1] - k[0x1E][1], z = raw[2] - k[0x1E][2], sg = ((const uint32_t *)k[0x1D])[1] & 0xFFFF ? 1 : -1;
        u = k[0x1D][0] + sg * (k[0x1F][0] * x + k[0x20][0] * y + k[0x21][0] * z);
        w = k[0x1F][1] * x + k[0x20][1] * y + k[0x21][1] * z;
        break;
    }
    case ZD_ENV_NORMAL: case ZD_BEND: case ZD_BEND_EDGE: {
        float e[2] = {0, 0}, zz = rawn[2], ew = 0;
        if (d->kind == ZD_BEND) zz = 1;
        const float nn[3] = {rawn[0], rawn[1], zz};
        for (int r = 0; r < 3; r++) {
            for (int j = 0; j < 2; j++) e[j] += (k[0x1A][j] * k[1 + r][j] + k[0x1B][j] * k[1 + r][3]) * nn[r];
            ew += k[1 + r][3] * nn[r];
        }
        if (d->kind == ZD_ENV_NORMAL) { u = 0.5f + e[0]; w = 0.5f + e[1]; o->c[3] = 48; break; }
        const int32_t *off = (const int32_t *)k[0x2D];
        float x = (o->clip[0] * q - ((float)off[0] / 16 - 0.5f)) * k[0x1D][0], y = (o->clip[1] * q - ((float)off[1] / 16 - 0.5f)) * k[0x1D][1];
        o->q = 1;
        if (d->kind == ZD_BEND) { o->s = x + e[0] * k[0x1E][0]; o->t = y + e[1] * k[0x1E][1]; memcpy(o->c, k[0x1C], 16); return; }
        ew *= ew;
        o->s = x + e[1] * k[0x1E][0] * ew * ew; o->t = y - e[0] * k[0x1E][1] * ew * ew;
        for (int j = 0; j < 4; j++) o->c[j] = k[0x1C][j] + 128 - k[0x1C][j] * ew;
        return;
    }
    }
    o->s = u * q; o->t = w * q;
}
