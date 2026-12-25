/* zoe_draw.c - reads the game's display lists and turns every VU1 batch into one draw call.
 *
 * The game has eight blocks of VU1 code, always loaded at the same place, and starts them by address, so the address says
 * what to do with the data; nothing of the VU1 is run. A model: constants to 0..3f, programs 015 and 000 (load them), then per
 * batch an UNPACK of a header (count, state packet, GIF tag) and three quadwords per vertex, and MSCNT, or MSCAL of a
 * preparing program (bones, shapes, reflections) and two MSCNT. The preparing ones are done here at their MSCAL. */
#include <math.h>
#include <string.h>
#include "hle.h"
#include "zoe_draw.h"

volatile uint8_t zd_at;
#define GS_MEM zd_gsm
#include "gs_mem.h"

uint32_t zd_block_version[16384], zd_uploads;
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
    for (uint32_t i = 0; i < n / 16; i++) { h ^= w[i] * 0xCC9E2D51u; h = (h << 13 | h >> 19) * 5 + 0xE6546B64u; }
    uint32_t r = 0;
    for (int k = 0; k < 4; k++) { r = (r ^ h[k]) * 0x85EBCA6Bu; r ^= r >> 15; }
    return r;
}

/* A block stays line by line, as it was sent, until something needs it in the GS's order: textures are nearly always read
 * in the format they were sent in, and both ways are then plain copies. */
static uint8_t lines_of[16384];                          /* 0: the GS's order; else 1 + the format */
static void settle(uint32_t at)
{
    if (!lines_of[at]) return;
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
    if (lines_of[at] == 1 + psm) return;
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

/* a whole transfer in one piece that starts at a block's corner; 0: not that */
static int image_blocks(const uint8_t *p, uint32_t n)
{
    int psm = tx.psm, bits = bpp(psm);
    if (psm != P32 && psm != P16 && psm != P16S && psm != P8 && psm != P4) return 0;
    const Block *b = layout(psm);
    uint32_t bytes = tx.w * tx.h * (uint32_t)bits / 8;
    if (tx.x || tx.y || tx.nrest || n < bytes || (bytes & 15) || (tx.w * (uint32_t)bits & 7) || tx.x0 % b->w || tx.y0 % b->h) return 0;
    uint32_t ver = hash(p, bytes) ^ (uint32_t)psm * 0x10001u ^ tx.w << 8, row = tx.w * (uint32_t)bits / 8, k = 0, line = b->w * (uint32_t)bits / 8;
    zd_uploads++;
    for (uint32_t y = 0; y < tx.h; y += b->h) for (uint32_t x = 0; x < tx.w; x += b->w, k++) {
        uint32_t at = block_at(psm, b, tx.bp, tx.bw, tx.x0 + x, tx.y0 + y), v = (ver + k) * 0x9E3779B1u;
        uint32_t lines = tx.h - y, len = row - x * (uint32_t)bits / 8;
        int part = lines < b->h || len < line;           /* the rest of the block stays as it is */
        if (lines > b->h) lines = b->h;
        if (len > line) len = line;
        if (part) unsettle(at, psm);
        else {
            if (zd_block_version[at] == v) continue;
            zd_block_version[at] = v;
            lines_of[at] = (uint8_t)(1 + psm);
            zd_stats.blocks++;
        }
        const uint8_t *s = p + y * row + x * (uint32_t)bits / 8;
        uint8_t *d = zd_gsm + 256 * at;
        for (uint32_t j = 0; j < lines; j++, s += row, d += line) memcpy(d, s, len);
        if (part) zd_block_version[at] = hash(zd_gsm + 256 * at, 256) ^ (uint32_t)psm;
    }
    tx.on = 0;
    return 1;
}

static void touch(uint32_t ver)                          /* after a transfer done pixel by pixel */
{
    zd_uploads++;
    const Block *b = layout(tx.psm);
    for (uint32_t y = tx.y0 - tx.y0 % b->h; y < tx.y0 + tx.h; y += b->h) for (uint32_t x = tx.x0 - tx.x0 % b->w; x < tx.x0 + tx.w; x += b->w) {
        uint32_t *v = &zd_block_version[block_of(tx.psm, tx.bp, tx.bw, x, y)];
        *v = (*v ^ ver ^ x << 16 ^ y) * 0x9E3779B1u + 1;
    }
}
static void image(const uint8_t *p, uint32_t n)
{
    int b = bpp(tx.psm);
    static uint32_t ver;
    zd_stats.upload_bytes += n;
    zd_at = ZD_AT_UPLOAD;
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
ZdRect zd_tex_rect(const ZdDraw *d, const void *verts)
{
    uint32_t h = 1u << (d->tex0 >> 30 & 15);
    ZdRect r = {0, 0, 1u << (d->tex0 >> 26 & 15), h};
    tile(d->clamp, 0, r.w, &r.x, &r.w);
    if (tile(d->clamp, 1, h, &r.y, &r.h) || !d->is_float) return r;
    const ZdVertF *f = verts;
    float hi = 0;
    for (uint32_t i = 0; i < d->nverts; i++) {
        float v = f[i].uv[1] / f[i].uv[2];
        if (!(v >= 0 && v <= 1)) return r;
        if (v > hi) hi = v;
    }
    uint32_t n = ((uint32_t)(hi * (float)h) + 1 + 15) & ~15u;
    if (n < h) r.h = n;
    return r;
}
uint32_t zd_tex_version(uint64_t t, ZdRect r)
{
    int psm = t >> 20 & 63;
    if (psm != P8 && psm != P4 && psm != P16 && psm != P16S) psm = P32;
    const Block *b = layout(psm);
    uint32_t bp = t & 0x3FFF, bw = t >> 14 & 63, v = r.w << 16 ^ r.h;
    for (uint32_t y = r.y - r.y % b->h; y < r.y + r.h; y += b->h) for (uint32_t x = r.x - r.x % b->w; x < r.x + r.w; x += b->w) v = mix(v, zd_block_version[block_at(psm, b, bp, bw, x, y)]);
    return v;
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
                const uint16_t *to = b->to;
                uint8_t *d = out + y * stride + (psm == P8 ? x : x / 2);
                if (lines_of[at] == 1 + psm) { for (int j = 0; j < 16; j++, d += stride, s += 16) memcpy(d, s, 16); continue; }
                settle(at);
                if (psm == P8) for (int j = 0; j < 16; j++, d += stride, to += 16) for (int i = 0; i < 16; i++) d[i] = s[to[i]];
                else for (int j = 0; j < 16; j++, d += stride, to += 32) for (int i = 0; i < 16; i++)
                    d[i] = (uint8_t)((s[to[2 * i] >> 1] >> 4 * (to[2 * i] & 1) & 15) | (s[to[2 * i + 1] >> 1] >> 4 * (to[2 * i + 1] & 1) & 15) << 4);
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
static void state(ZdDraw *d, uint32_t prim)
{
    int cx = prim >> 9 & 1;
    d->prim = prim;
    d->tex0 = gr[6 + cx]; d->clamp = gr[8 + cx]; d->tex1 = gr[0x14 + cx]; d->alpha = gr[0x42 + cx]; d->test = gr[0x47 + cx];
    d->frame = gr[0x4C + cx]; d->zbuf = gr[0x4E + cx]; d->scissor = gr[0x40 + cx]; d->xyoffset = gr[0x18 + cx];
    d->texa = gr[0x3B]; d->fogcol = gr[0x3D]; d->colclamp = gr[0x46]; d->pabe = gr[0x49]; d->fba = gr[0x4A + cx];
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
        state(&d, prim & ~0x100u);
        d.kind = d.base = ZD_SCREEN; d.is_float = 1; d.nverts = d.nidx = (uint32_t)need[type];
        d.hdr[0][0] = (float)pv.fog;
        zd_be_draw(&d, pv.v, idx);
        zd_stats.batches++; zd_stats.verts += d.nverts;
    }
    switch (type) {
    case 2: pv.v[0] = pv.v[1]; pv.n = 1; break;
    case 4: pv.v[0] = pv.v[1]; pv.v[1] = pv.v[2]; pv.n = 2; break;
    case 5: pv.v[1] = pv.v[2]; pv.n = 2; break;
    default: pv.n = 0;
    }
}
static uint32_t shown = ~0u;                             /* the buffer being drawn */
static void gsreg(uint32_t r, uint64_t v)
{
    if (r == 0x4C && (v & 0x1FF) != shown) { shown = v & 0x1FF; if (zd_be_flip) zd_be_flip(); }       /* the other one: a new frame */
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
            if (tx.on) image(p, 16 * k);
            g->loop -= k; n -= k - 1; p += 16 * (k - 1);
            if (!g->loop) g->active = 0;
        }
    }
}

/* ------------------------------------------------------------------ batches */
typedef union { uint32_t w[4]; float f[4]; } Q;
static Q vum[1024] __attribute__((aligned(16)));
static ZdConst K;                                        /* what programs 015 and 000 have loaded */
static uint32_t main_prog, skip;                         /* skip: MSCNTs that belong to a batch already done */
static struct { uint32_t cl, wl, base, ofst, tops, dbf, mask, row[4], col[4], mode; } vif = {.cl = 1, .wl = 1};
static union Verts { ZdVertI i[256]; ZdVertF f[256]; } bufs[2], *pcur = &bufs[0], *pprev = &bufs[1];      /* this batch's, the one's before */
#define cur (*pcur)
#define prev (*pprev)
static uint16_t idx[768];
static ZdDraw last;                                      /* the batch before: reflections draw it again */
static uint32_t last_n;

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

static const Q *packets(uint32_t top)                    /* the batch's state packet; returns its GIF tag */
{
    if (vum[(top + 2) & 1023].w[1]) {
        const Q *t = &vum[(top + 0xF0) & 1023];
        uint32_t n = t->w[0] & 0x7FFF;
        for (uint32_t i = 1; i <= n && i < 16; i++) { uint64_t v; memcpy(&v, t[i].w, 8); gsreg(t[i].w[2], v); }
    }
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
    int kind = kind_of(main_prog);
    uint32_t n = vum[top + 2].w[0] & 0x7FFF, at = top + 0xF0 + vum[top + 2].w[1];
    if (kind < 0) { if (!zd_stats.unknown++) LOG("zoe_draw: unknown VU1 program %03x\n", main_prog); return; }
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
    d.to_clip = main_prog == 0x0a5 || main_prog == 0x106 || main_prog == 0x27b || main_prog == 0x30e || main_prog == 0x3db;
    d.cull = (main_prog == 0x27b || main_prog == 0x30e) && !(vum[top + 2].w[3] & 0x10);
    const Q *v = &vum[at];
    uint32_t type = prim & 7;
    if (d.is_float) {
        ZdVertF *o = cur.f;
        for (uint32_t i = 0; i < n; i++, v += 3, o++) {
            memcpy(o->uv, v[0].f, 12); memcpy(o->p, v[2].f, 12);
            for (int k = 0; k < 4; k++) o->c[k] = (uint8_t)(int32_t)v[1].f[k];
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
    state(&d, prim);
    zd_stats.batches++; zd_stats.verts += n; zd_stats.tris += d.nidx / 3;
    if (d.nidx) zd_be_draw(&d, &cur, idx);
    zd_at = ZD_AT_BATCH;
    union Verts *t = pcur;
    pcur = pprev; pprev = t;                             /* (9 KB: a copy of it for each batch was a quarter of all the time) */
    last = d; last_n = n;
    zd_at = ZD_AT_LISTS;
}

static void again(uint32_t top, int kind)                /* the previous batch with a texture position made from something else */
{
    zd_at = ZD_AT_AGAIN;
    uint32_t n = vum[top + 2].w[0] & 0x7FFF;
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
    state(&d, prim);
    zd_stats.batches++; zd_stats.verts += n; zd_stats.tris += d.nidx / 3;
    if (d.nidx) zd_be_draw(&d, &prev, idx);
}

static void start(uint32_t pc, int cont)
{
    uint32_t top = vif.tops;
    vif.dbf ^= 1;
    vif.tops = vif.base + (vif.dbf ? vif.ofst : 0);
    if (cont) { if (skip) skip--; else batch(top, 0, 0, 0, 0); return; }
    skip = 0;
    switch (pc) {
    case 0x015: return;                                  /* only chooses where the next MSCNT goes on */
    case 0x000:
        memcpy(&vum[0x35], &vum[9], 80);
        vum[0x34] = vum[0];
        memcpy(K.m, vum, sizeof K.m);
        main_prog = vum[0].w[0] & 0x7FF;
        const_gen++;
        return;
    case 0x638: case 0x63f: case 0x646: case 0x650: case 0x65a: case 0x65d: {    /* frame, depth and offset of the frame */
        uint32_t t = pc == 0x638 || pc == 0x646 || pc == 0x65a ? 0x2F : 0x32, off = 0x2D;
        uint64_t v;
        if (pc == 0x646 || pc == 0x650) t = pc == 0x646 ? 0x2F : 0x32;
        Q *f = &vum[t];
        if (pc == 0x638 || pc == 0x63f) { f->w[1] = vum[t + 1].w[1]; }                            /* the frame's write mask */
        memcpy(&v, f->w, 8); gsreg(f->w[2], v);
        (void)off;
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
    default: if (!zd_stats.unknown++) LOG("zoe_draw: unknown VU1 start %03x\n", pc); return;
    }
    skip = 2;
}

/* ------------------------------------------------------------------ VIF1 */
static void unpack(uint32_t code, const uint8_t *s)
{
    uint32_t vn = code >> 26 & 3, vl = code >> 24 & 3, num = code >> 16 & 255, a = code & 0x3FF, usn = code >> 14 & 1, m = code >> 28 & 1;
    if (!num) num = 256;
    if (code >> 15 & 1) a += vif.tops;
    if (vif.cl == vif.wl && !m && !vif.mode && a + num <= 1024) {
        if (vn == 3 && vl == 0) {
            memcpy(&vum[a], s, 16 * num);
            if (a < 0x40) { memcpy(K.m[a], s, 16 * (num < 0x40 - a ? num : 0x40 - a)); const_gen++; }
            return;
        }
        if (vn == 2 && vl == 1 && !usn) {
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
    case 0x20: vif.mask = p[0]; break;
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
        if (l && (l > n || cmd == 0x50 || cmd == 0x51)) { part.need = l; part.have = 0; part.code = w; part.direct = cmd == 0x50 || cmd == 0x51; continue; }
        if (w & 0x7F000000) command(w, p);
        p += l; n -= l;
    }
}

/* ------------------------------------------------------------------ DMA */
static const uint32_t *qmem(uint32_t a)
{
    if ((a & 0x80000000u) || (a >> 28) == 7) return (const uint32_t *)(const void *)(hle_spr + (a & 0x3FF0));
    a &= 0x1FFFFFF0;
    return a < hle_ram_end ? (const uint32_t *)(const void *)(hle_ram + a) : NULL;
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
void zd_kick(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr)
{
    uint32_t ret[2];
    int asp = 0;
    if (ch == 1 && !(chcr & 1)) return;
    send(ch, madr, qwc);
    if ((chcr >> 2 & 3) != 1) return;
    for (int guard = 0; guard < 200000; guard++) {
        const uint32_t *w = qmem(tadr);
        if (!w) return;
        uint32_t n = w[0] & 0xFFFF, a = w[1], data = tadr + 16;
        int end = 0;
        switch (w[0] >> 28 & 7) {
        case 0: data = a; end = 1; break;
        case 1: tadr = data + 16 * n; break;
        case 2: tadr = a; break;
        case 3: case 4: data = a; tadr += 16; break;
        case 5: if (asp < 2) ret[asp++] = data + 16 * n; tadr = a; break;
        case 6: if (asp) tadr = ret[--asp]; else end = 1; break;
        default: end = 1;
        }
        if ((chcr >> 6 & 1) && ch == 1) vif_words(w + 2, 2);
        send(ch, data, n);
        if (end || ((w[0] >> 31) && (chcr & 0x80))) return;
    }
}

/* ------------------------------------------------------------------ the vertex programs */
#define MUL(o, m, x, y, z, w) for (int k_ = 0; k_ < 4; k_++) (o)[k_] = (m)[0][k_] * (x) + (m)[1][k_] * (y) + (m)[2][k_] * (z) + (m)[3][k_] * (w)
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
