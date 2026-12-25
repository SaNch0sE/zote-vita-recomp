/* gs_ref.c - a reference picture for writing a pack's renderer: carries out what the game sends to the graphics hardware
 * the slow and plain way. DMA chains -> VIF1 -> VU1 (interpreted) -> GIF -> GS (one pixel at a time). PC only.
 * Written from the public hardware documentation. Left out: local-to-host transfers, mipmaps (level 0 is used), AA1. */
#include <math.h>
#include <stdlib.h>
#include "hle.h"
#include "gs_ref.h"

int gsr_draw = 1, gsr_log, gsr_census;
FILE *gsr_vif;
void (*gsr_on_run)(uint32_t, const uint8_t *, const uint8_t *, uint32_t);

typedef union { uint32_t w[4]; float f[4]; uint64_t d[2]; uint8_t b[16]; } Q;
static uint8_t vum[0x4000] __attribute__((aligned(16))), vup[0x4000] __attribute__((aligned(16)));
static uint8_t gsm[0x400000];
static struct { uint32_t prog[2048], prims[8], xgkick, img, tris, unknown; uint64_t pix; } st;

/* ================================================================== GS memory layout */
static const uint8_t B32[4][8] = {{0,1,4,5,16,17,20,21},{2,3,6,7,18,19,22,23},{8,9,12,13,24,25,28,29},{10,11,14,15,26,27,30,31}};
static const uint8_t B16[8][4] = {{0,2,8,10},{1,3,9,11},{4,6,12,14},{5,7,13,15},{16,18,24,26},{17,19,25,27},{20,22,28,30},{21,23,29,31}};
static const uint8_t B16S[8][4] = {{0,2,16,18},{1,3,17,19},{8,10,24,26},{9,11,25,27},{4,6,20,22},{5,7,21,23},{12,14,28,30},{13,15,29,31}};
static const uint8_t C32[2][8] = {{0,1,4,5,8,9,12,13},{2,3,6,7,10,11,14,15}};
static const uint8_t C16[2][16] = {{0,2,8,10,16,18,24,26,1,3,9,11,17,19,25,27},{4,6,12,14,20,22,28,30,5,7,13,15,21,23,29,31}};
static const uint8_t C8[8][16] = {
    {0,4,16,20,32,36,48,52,2,6,18,22,34,38,50,54},{8,12,24,28,40,44,56,60,10,14,26,30,42,46,58,62},
    {33,37,49,53,1,5,17,21,35,39,51,55,3,7,19,23},{41,45,57,61,9,13,25,29,43,47,59,63,11,15,27,31},
    {96,100,112,116,64,68,80,84,98,102,114,118,66,70,82,86},{104,108,120,124,72,76,88,92,106,110,122,126,74,78,90,94},
    {65,69,81,85,97,101,113,117,67,71,83,87,99,103,115,119},{73,77,89,93,105,109,121,125,75,79,91,95,107,111,123,127}};
static uint32_t c4(uint32_t x, uint32_t y)               /* nibble in a 32x16 block */
{
    static const uint8_t a[8] = {0,8,32,40,64,72,96,104};
    uint32_t col = y >> 2, r = y & 3, i = x & 7, base = (x >> 3) * 2;
    if (((r >> 1) ^ (col & 1))) i ^= 4;                  /* the second half of a column swaps its words */
    return col * 128 + base + a[i] + ((r & 1) ? 16 : 0) + ((r >> 1) ? 1 : 0);
}

enum { P32 = 0, P24 = 1, P16 = 2, P16S = 10, P8 = 0x13, P4 = 0x14, P8H = 0x1B, P4HL = 0x24, P4HH = 0x2C, Z32 = 0x30, Z24 = 0x31,
       Z16 = 0x32, Z16S = 0x3A };

/* unit index (word, halfword, byte or nibble) of a pixel; bp in blocks of 256 bytes, bw in 64 pixels */
static uint32_t addr(int psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    uint32_t b, z = (psm & 0x30) == 0x30 && psm >= 0x30 ? 24 : 0;
    switch (psm) {
    default:                                             /* 32-bit layouts */
        b = bp + ((y >> 5) * bw + (x >> 6)) * 32 + (B32[y >> 3 & 3][x >> 3 & 7] ^ z);
        return ((b & 0x3FFF) * 64 + (y >> 1 & 3) * 16 + C32[y & 1][x & 7]) & 0xFFFFF;
    case P16: case Z16:
        b = bp + ((y >> 6) * bw + (x >> 6)) * 32 + (B16[y >> 3 & 7][x >> 4 & 3] ^ z);
        return ((b & 0x3FFF) * 128 + (y >> 1 & 3) * 32 + C16[y & 1][x & 15]) & 0x1FFFFF;
    case P16S: case Z16S:
        b = bp + ((y >> 6) * bw + (x >> 6)) * 32 + (B16S[y >> 3 & 7][x >> 4 & 3] ^ z);
        return ((b & 0x3FFF) * 128 + (y >> 1 & 3) * 32 + C16[y & 1][x & 15]) & 0x1FFFFF;
    case P8:
        b = bp + ((y >> 6) * (bw >> 1) + (x >> 7)) * 32 + B32[y >> 4 & 3][x >> 4 & 7];
        return ((b & 0x3FFF) * 256 + (y >> 3 & 1) * 128 + C8[y & 7][x & 15]) & 0x3FFFFF;
    case P4:
        b = bp + ((y >> 7) * (bw >> 1) + (x >> 7)) * 32 + B16[y >> 4 & 7][x >> 5 & 3];
        return ((b & 0x3FFF) * 512 + c4(x & 31, y & 15)) & 0x7FFFFF;
    }
}
#define M32 ((uint32_t *)(void *)gsm)
#define M16 ((uint16_t *)(void *)gsm)
static uint32_t rd(int psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    uint32_t a = addr(psm, bp, bw, x, y);
    switch (psm) {
    case P32: case Z32: return M32[a];
    case P24: case Z24: return M32[a] & 0xFFFFFF;
    case P16: case P16S: case Z16: case Z16S: return M16[a];
    case P8: return gsm[a];
    case P4: return gsm[a >> 1] >> (a & 1) * 4 & 15;
    case P8H: return M32[a] >> 24;
    case P4HL: return M32[a] >> 24 & 15;
    case P4HH: return M32[a] >> 28;
    }
    return 0;
}
static void wr(int psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t v)
{
    uint32_t a = addr(psm, bp, bw, x, y), *w = &M32[a & 0xFFFFF];
    switch (psm) {
    case P32: case Z32: *w = v; break;
    case P24: case Z24: *w = (*w & 0xFF000000u) | (v & 0xFFFFFF); break;
    case P16: case P16S: case Z16: case Z16S: M16[a] = (uint16_t)v; break;
    case P8: gsm[a] = (uint8_t)v; break;
    case P4: gsm[a >> 1] = (uint8_t)((a & 1) ? (gsm[a >> 1] & 15) | (v & 15) << 4 : (gsm[a >> 1] & 0xF0) | (v & 15)); break;
    case P8H: *w = (*w & 0xFFFFFF) | v << 24; break;
    case P4HL: *w = (*w & 0xF0FFFFFF) | (v & 15) << 24; break;
    case P4HH: *w = (*w & 0x0FFFFFFF) | (v & 15) << 28; break;
    }
}
static int bpp(int psm)
{
    switch (psm) {
    case P32: case Z32: return 32;
    case P24: case Z24: return 24;
    case P16: case P16S: case Z16: case Z16S: return 16;
    case P8: case P8H: return 8;
    default: return 4;
    }
}

/* ================================================================== GS registers and drawing */
static uint64_t gr[256];
typedef struct { float s, t, q; int32_t x, y; uint32_t z; uint8_t c[4]; int fog; uint32_t u, v; } V;
static V vq[3], cur;
static int nv;
static uint32_t clut[256];                               /* as stored: 32 or 16 bits */
static struct { int on; uint32_t x, y, w, h, x0, y0, bp, bw; int psm; uint8_t rest[16]; int nrest; } tx;

static uint32_t from16(uint32_t v, int forced)           /* TEXA */
{
    uint32_t ta0 = gr[0x3B] & 0xFF, ta1 = gr[0x3B] >> 32 & 0xFF, aem = gr[0x3B] >> 15 & 1;
    if (forced) return (v & 0xFFFFFF) | ((aem && !(v & 0xFFFFFF)) ? 0 : ta0) << 24;
    uint32_t a = (v & 0x8000) ? ta1 : (aem && !(v & 0x7FFF)) ? 0 : ta0;
    return (v & 31) << 3 | (v >> 5 & 31) << 11 | (v >> 10 & 31) << 19 | a << 24;
}

static void load_clut(uint64_t t)
{
    uint32_t cbp = t >> 37 & 0x3FFF, cpsm = t >> 51 & 15, csm = t >> 55 & 1, csa = t >> 56 & 31, cld = t >> 61 & 7;
    static uint32_t cbp0, cbp1;
    int psm = t >> 20 & 63, four = psm == P4 || psm == P4HL || psm == P4HH;
    if (!cld || cld > 5 || (psm != P8 && psm != P8H && !four)) return;
    if (cld == 2) cbp0 = cbp;
    if (cld == 3) cbp1 = cbp;
    if (cld == 4) { if (cbp0 == cbp) return; cbp0 = cbp; }
    if (cld == 5) { if (cbp1 == cbp) return; cbp1 = cbp; }
    uint32_t n = four ? 16 : 256, cp = cpsm == 0 ? P32 : cpsm == 1 ? P24 : cpsm == 2 ? P16 : P16S, off = csa * 16;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v;
        if (csm) {                                       /* CSM2: one line, TEXCLUT */
            uint32_t cbw = gr[0x1C] & 63, cou = (gr[0x1C] >> 6 & 63) * 16, cov = gr[0x1C] >> 12 & 0x3FF;
            v = rd(cp, cbp, cbw, cou + i, cov);
        } else if (four) v = rd(cp, cbp, 1, i & 7, i >> 3);
        else { uint32_t k = (i & 0xE7) | (i & 8) << 1 | (i & 16) >> 1; v = rd(cp, cbp, 1, k & 15, k >> 4); }
        clut[(off + i) & 255] = v;
    }
}

static uint32_t texel(uint64_t t, uint32_t u, uint32_t v)
{
    int psm = t >> 20 & 63;
    uint32_t p = rd(psm, t & 0x3FFF, t >> 14 & 63, u, v);
    if (psm == P32) return p;
    if (psm == P24) return from16(p, 1);
    if (psm == P16 || psm == P16S) return from16(p, 0);
    uint32_t cpsm = t >> 51 & 15, csa = t >> 56 & 31;
    if (psm != P8 && psm != P8H) p += csa * 16;
    p = clut[p & 255];
    return cpsm == 0 ? p : cpsm == 1 ? from16(p, 1) : from16(p, 0);
}
static uint32_t wrapc(int32_t u, int mode, uint32_t lg, uint32_t mn, uint32_t mx)
{
    int32_t n = 1 << (lg > 10 ? 10 : lg);
    if (mode == 0) return (uint32_t)u & (n - 1);
    if (mode == 1) return u < 0 ? 0 : u >= n ? (uint32_t)n - 1 : (uint32_t)u;
    if (mode == 2) return u < (int32_t)mn ? mn : u > (int32_t)mx ? mx : (uint32_t)u;
    return ((uint32_t)u & mn) | mx;
}
static void sample(int cx, int32_t u16, int32_t v16, uint8_t o[4])      /* 1/16 texel */
{
    uint64_t t = gr[6 + cx], cl = gr[8 + cx];
    uint32_t tw = t >> 26 & 15, th = t >> 30 & 15, wms = cl & 3, wmt = cl >> 2 & 3;
    uint32_t u0 = cl >> 4 & 0x3FF, u1 = cl >> 14 & 0x3FF, v0 = cl >> 24 & 0x3FF, v1 = cl >> 34 & 0x3FF;
#define T(a, b) texel(t, wrapc(a, wms, tw, u0, u1), wrapc(b, wmt, th, v0, v1))
    if (!(gr[0x14 + cx] >> 5 & 1)) { uint32_t p = T(u16 >> 4, v16 >> 4); memcpy(o, &p, 4); return; }
    u16 -= 8; v16 -= 8;
    int32_t u = u16 >> 4, v = v16 >> 4, fu = u16 & 15, fv = v16 & 15;
    uint32_t p[4] = {T(u, v), T(u + 1, v), T(u, v + 1), T(u + 1, v + 1)};
#undef T
    for (int k = 0; k < 4; k++) {
        int a = p[0] >> 8 * k & 255, b = p[1] >> 8 * k & 255, c = p[2] >> 8 * k & 255, d = p[3] >> 8 * k & 255;
        o[k] = (uint8_t)((a * (16 - fu) * (16 - fv) + b * fu * (16 - fv) + c * (16 - fu) * fv + d * fu * fv) >> 8);
    }
}

typedef struct { float z, c[4], s, t, q, fog, u, v; } A;  /* interpolated values */
static void pixel(int cx, int x, int y, const A *a, uint32_t prim, uint32_t zc)
{
    uint64_t fr = gr[0x4C + cx], zb = gr[0x4E + cx], te = gr[0x47 + cx], al = gr[0x42 + cx], sc = gr[0x40 + cx];
    if (x < (int)(sc & 0x7FF) || x > (int)(sc >> 16 & 0x7FF) || y < (int)(sc >> 32 & 0x7FF) || y > (int)(sc >> 48 & 0x7FF)) return;
    uint32_t fbp = (fr & 0x1FF) * 32, fbw = fr >> 16 & 63, fmsk = fr >> 32, zbp = (zb & 0x1FF) * 32, zmsk = zb >> 32 & 1;
    int fpsm = fr >> 24 & 63, zpsm = 0x30 | (zb >> 24 & 15), c[4];
    st.pix++;
    for (int k = 0; k < 4; k++) c[k] = a->c[k] < 0 ? 0 : a->c[k] > 255 ? 255 : (int)a->c[k];
    if (prim & 0x10) {
        uint8_t tc[4];
        int32_t u, v;
        uint64_t t = gr[6 + cx];
        if (prim & 0x100) { u = (int32_t)a->u; v = (int32_t)a->v; }
        else {
            float q = a->q != 0 ? 1 / a->q : 0;
            u = (int32_t)floorf(a->s * q * (float)(16 << (t >> 26 & 15)));
            v = (int32_t)floorf(a->t * q * (float)(16 << (t >> 30 & 15)));
        }
        sample(cx, u, v, tc);
        int tcc = t >> 34 & 1, fn = t >> 35 & 3, ca = c[3];
        for (int k = 0; k < 3; k++) {
            int m = tc[k] * c[k] >> 7;
            if (fn == 1) m = tc[k];
            else if (fn >= 2) m += ca;
            c[k] = m > 255 ? 255 : m;
        }
        if (tcc) { int m = fn == 0 ? tc[3] * ca >> 7 : fn == 2 ? tc[3] + ca : tc[3]; c[3] = m > 255 ? 255 : m; }
    }
    if (prim & 0x20) {
        int f = (int)a->fog;
        for (int k = 0; k < 3; k++) c[k] = (f * c[k] + (255 - f) * (int)(gr[0x3D] >> 8 * k & 255)) >> 8;
    }
    int wrgb = 1, wa = 1, wz = !zmsk;
    if (te & 1) {
        int ref = te >> 4 & 255, ok = 1, v = c[3];
        switch (te >> 1 & 7) {
        case 0: ok = 0; break;
        case 1: break;
        case 2: ok = v < ref; break;
        case 3: ok = v <= ref; break;
        case 4: ok = v == ref; break;
        case 5: ok = v >= ref; break;
        case 6: ok = v > ref; break;
        case 7: ok = v != ref; break;
        }
        if (!ok) switch (te >> 12 & 3) {
        case 0: return;
        case 1: wz = 0; break;
        case 2: wrgb = wa = 0; break;
        case 3: wz = wa = 0; break;
        }
    }
    uint32_t old = rd(fpsm, fbp, fbw, x, y), d32 = fpsm == P32 ? old : fpsm == P24 ? (old | 0x80000000u) : 0;
    if (fpsm == P16 || fpsm == P16S)
        d32 = (old & 31) << 3 | (old >> 5 & 31) << 11 | (old >> 10 & 31) << 19 | (old & 0x8000) << 16;
    if ((te >> 14 & 1) && fpsm != P24 && (d32 >> 31) != (te >> 15 & 1)) return;
    if (te >> 16 & 1) {
        uint32_t zt = te >> 17 & 3, zo;
        if (zt == 0) return;
        if (zt > 1) { zo = rd(zpsm, zbp, fbw, x, y); if (zt == 2 ? zc < zo : zc <= zo) return; }
    } else wz = 0;
    if ((prim & 0x40) && !((gr[0x49] & 1) && !(c[3] & 0x80))) {
        int cs[4], cd[4], as = c[3], ad = d32 >> 24, fix = al >> 32 & 255;
        for (int k = 0; k < 3; k++) { cs[k] = c[k]; cd[k] = d32 >> 8 * k & 255; }
        int sa = al & 3, sb = al >> 2 & 3, scc = al >> 4 & 3, sd = al >> 6 & 3, f = scc == 0 ? as : scc == 1 ? ad : fix;
        for (int k = 0; k < 3; k++) {
            int p = sa == 0 ? cs[k] : sa == 1 ? cd[k] : 0, q = sb == 0 ? cs[k] : sb == 1 ? cd[k] : 0;
            int r = sd == 0 ? cs[k] : sd == 1 ? cd[k] : 0, v = ((p - q) * f >> 7) + r;
            c[k] = (gr[0x46] & 1) ? (v < 0 ? 0 : v > 255 ? 255 : v) : v & 255;
        }
    }
    if (gr[0x4A + cx] & 1) c[3] |= 0x80;
    uint32_t v = (uint32_t)c[0] | (uint32_t)c[1] << 8 | (uint32_t)c[2] << 16 | (uint32_t)c[3] << 24;
    uint32_t keep = fmsk | (wrgb ? 0 : 0xFFFFFF) | (wa ? 0 : 0xFF000000u);
    v = (v & ~keep) | (d32 & keep);
    if (fpsm == P16 || fpsm == P16S) v = (v >> 3 & 31) | (v >> 11 & 31) << 5 | (v >> 19 & 31) << 10 | (v >> 16 & 0x8000);
    if (keep != 0xFFFFFFFFu) wr(fpsm, fbp, fbw, x, y, v);
    if (wz) wr(zpsm, zbp, fbw, x, y, zc);
}
static uint32_t zclip(double z, int cx)
{
    int p = gr[0x4E + cx] >> 24 & 15;
    double m = p == 0 ? 4294967295.0 : p == 1 ? 16777215.0 : 65535.0;
    return z <= 0 ? 0 : z >= m ? (uint32_t)m : (uint32_t)z;
}
static void put(A *a, const V *v)
{
    a->z = 0; a->s = v->s; a->t = v->t; a->q = v->q; a->fog = (float)v->fog; a->u = (float)v->u; a->v = (float)v->v;
    for (int k = 0; k < 4; k++) a->c[k] = v->c[k];
}
/* which states are drawn with, per VU1 program (000: straight from the CPU) */
static struct { uint32_t prog, prim, n; uint64_t tex, test, alpha, frame, zbuf, clamp, tex1; } cen[4096];
static uint32_t ncen, prog_now;
static void census(uint32_t prim, int cx)
{
    uint64_t t = (prim & 0x10) ? gr[6 + cx] : 0;
    t = (t >> 20 & 63) | (t >> 34 & 7) << 8 | (((t >> 20 & 63) >= 0x13) ? (t >> 51 & 15) << 12 | (t >> 55 & 1) << 16 : 0);
    uint64_t al = (prim & 0x40) ? gr[0x42 + cx] : ~0ull, cp = (prim & 0x10) ? gr[8 + cx] & 15 : 0, t1 = (prim & 0x10) ? gr[0x14 + cx] & 0x1E0 : 0;
    uint32_t i = 0;
    prim &= 0x3FF;
    for (; i < ncen; i++)
        if (cen[i].prog == prog_now && cen[i].prim == prim && cen[i].tex == t && cen[i].test == gr[0x47 + cx] && cen[i].alpha == al &&
            cen[i].frame == gr[0x4C + cx] && cen[i].zbuf == gr[0x4E + cx] && cen[i].clamp == cp && cen[i].tex1 == t1) break;
    if (i == 4096) return;
    if (i == ncen) {
        ncen++;
        cen[i].prog = prog_now; cen[i].prim = prim; cen[i].tex = t; cen[i].test = gr[0x47 + cx]; cen[i].alpha = al;
        cen[i].frame = gr[0x4C + cx]; cen[i].zbuf = gr[0x4E + cx]; cen[i].clamp = cp; cen[i].tex1 = t1; cen[i].n = 0;
    }
    cen[i].n++;
}

static void draw(const V *v, int n)
{
    uint32_t prim = gr[0x1A] & 1 ? (uint32_t)gr[0] : (uint32_t)((gr[0] & 7) | (gr[0x1B] & 0x7F8));
    int type = gr[0] & 7, cx = prim >> 9 & 1;
    st.prims[type]++;
    if (!gsr_draw) return;
    if (gsr_census) census(prim, cx);
    if (gsr_log > 0) {
        gsr_log--;
        LOG("gs_ref: prim %x n %d:", prim, n);
        for (int i = 0; i < n; i++)
            LOG(" (%.1f %.1f %x c %d %d %d %d uv %u %u st %g %g %g)", (v[i].x - (int)(gr[0x18 + cx] & 0xFFFF)) / 16.0,
                (v[i].y - (int)(gr[0x18 + cx] >> 32 & 0xFFFF)) / 16.0, v[i].z, v[i].c[0], v[i].c[1], v[i].c[2], v[i].c[3], v[i].u, v[i].v, v[i].s, v[i].t, v[i].q);
        LOG(" tex0 %llx test %llx alpha %llx frame %llx sc %llx\n", (unsigned long long)gr[6 + cx], (unsigned long long)gr[0x47 + cx],
            (unsigned long long)gr[0x42 + cx], (unsigned long long)gr[0x4C + cx], (unsigned long long)gr[0x40 + cx]);
    }
    int32_t ox = gr[0x18 + cx] & 0xFFFF, oy = gr[0x18 + cx] >> 32 & 0xFFFF;
    double X[3], Y[3];
    A a[3];
    for (int i = 0; i < n; i++) { X[i] = (v[i].x - ox) / 16.0; Y[i] = (v[i].y - oy) / 16.0; put(&a[i], &v[i]); }
    int flat = !(prim & 8);
    if (flat) for (int i = 0; i < n - 1; i++) for (int k = 0; k < 4; k++) a[i].c[k] = a[n - 1].c[k];
    if (type == 0) { pixel(cx, (int)floor(X[0]), (int)floor(Y[0]), &a[0], prim, zclip(v[0].z, cx)); return; }
    if (type == 1 || type == 2) {
        double dx = X[1] - X[0], dy = Y[1] - Y[0];
        int steps = (int)ceil(fmax(fabs(dx), fabs(dy)));
        if (steps > 4096) return;
        for (int i = 0; i < steps; i++) {
            float f = (float)i / (float)steps;
            A p;
            for (unsigned k = 0; k < sizeof(A) / 4; k++) ((float *)&p)[k] = ((float *)&a[0])[k] * (1 - f) + ((float *)&a[1])[k] * f;
            pixel(cx, (int)floor(X[0] + dx * f), (int)floor(Y[0] + dy * f), &p, prim, zclip(v[0].z * (1.0 - f) + v[1].z * (double)f, cx));
        }
        return;
    }
    if (type == 6) {                                     /* sprite */
        int l = X[0] < X[1] ? 0 : 1, t = Y[0] < Y[1] ? 0 : 1;
        int x0 = (int)ceil(X[l]), x1 = (int)ceil(X[!l]), y0 = (int)ceil(Y[t]), y1 = (int)ceil(Y[!t]);
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > 2048) x1 = 2048;
        if (y1 > 2048) y1 = 2048;
        for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
            float fx = (float)((x - X[0]) / (X[1] - X[0])), fy = (float)((y - Y[0]) / (Y[1] - Y[0]));
            A p = a[1];
            p.s = a[0].s + (a[1].s - a[0].s) * fx; p.t = a[0].t + (a[1].t - a[0].t) * fy;
            p.u = a[0].u + (a[1].u - a[0].u) * fx; p.v = a[0].v + (a[1].v - a[0].v) * fy;
            pixel(cx, x, y, &p, prim, zclip(v[1].z, cx));
        }
        return;
    }
    double ar = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
    if (ar == 0) return;
    st.tris++;
    int x0 = (int)ceil(fmin(X[0], fmin(X[1], X[2]))), x1 = (int)ceil(fmax(X[0], fmax(X[1], X[2])));
    int y0 = (int)ceil(fmin(Y[0], fmin(Y[1], Y[2]))), y1 = (int)ceil(fmax(Y[0], fmax(Y[1], Y[2])));
    uint64_t sc = gr[0x40 + cx];
    if (x0 < (int)(sc & 0x7FF)) x0 = sc & 0x7FF;
    if (x1 > (int)(sc >> 16 & 0x7FF) + 1) x1 = (int)(sc >> 16 & 0x7FF) + 1;
    if (y0 < (int)(sc >> 32 & 0x7FF)) y0 = sc >> 32 & 0x7FF;
    if (y1 > (int)(sc >> 48 & 0x7FF) + 1) y1 = (int)(sc >> 48 & 0x7FF) + 1;
    int s = ar < 0 ? -1 : 1;
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
        double w[3];
        int in = 1;
        for (int i = 0; i < 3 && in; i++) {              /* top-left rule */
            int j = (i + 1) % 3, k = (i + 2) % 3;
            double e = ((X[k] - X[j]) * (y - Y[j]) - (Y[k] - Y[j]) * (x - X[j])) * s;
            double ex = (X[k] - X[j]) * s, ey = (Y[k] - Y[j]) * s;
            if (e < 0 || (e == 0 && !(ey < 0 || (ey == 0 && ex > 0)))) in = 0;
            w[i] = e / (ar * s);
        }
        if (!in) continue;
        A p;
        for (unsigned k = 0; k < sizeof(A) / 4; k++)
            ((float *)&p)[k] = (float)(((float *)&a[0])[k] * w[0] + ((float *)&a[1])[k] * w[1] + ((float *)&a[2])[k] * w[2]);
        pixel(cx, x, y, &p, prim, zclip(v[0].z * w[0] + v[1].z * w[1] + v[2].z * w[2], cx));
    }
}
static void vertex(int kick)
{
    static const int need[8] = {1, 2, 2, 3, 3, 3, 2, 99};
    int type = gr[0] & 7;
    vq[nv++] = cur;
    if (nv < need[type]) { if (nv > 2) nv = 2; return; }
    if (kick) draw(vq, need[type]);
    switch (type) {
    case 2: vq[0] = vq[1]; nv = 1; break;
    case 4: vq[0] = vq[1]; vq[1] = vq[2]; nv = 2; break;
    case 5: vq[1] = vq[2]; nv = 2; break;
    default: nv = 0;
    }
}

static void image(const uint8_t *p, uint32_t n)           /* host -> local */
{
    if (!tx.on) return;
    st.img += n;
    int b = bpp(tx.psm);
    while (n && tx.on) {
        uint32_t v[2], nvv = 1;
        if (b >= 8) {
            uint32_t need = (uint32_t)b / 8;
            while (tx.nrest < (int)need && n) { tx.rest[tx.nrest++] = *p++; n--; }
            if (tx.nrest < (int)need) return;
            v[0] = 0;
            memcpy(v, tx.rest, need);
            tx.nrest = 0;
        } else { v[0] = *p & 15; v[1] = *p >> 4; p++; n--; nvv = 2; }
        for (uint32_t i = 0; i < nvv && tx.on; i++) {
            wr(tx.psm, tx.bp, tx.bw, (tx.x0 + tx.x) & 2047, (tx.y0 + tx.y) & 2047, v[i]);
            if (++tx.x == tx.w) { tx.x = 0; if (++tx.y == tx.h) tx.on = 0; }
        }
    }
}
static void gsreg(uint32_t r, uint64_t v)
{
    r &= 0xFF;
    switch (r) {
    case 0x00: gr[0] = v; nv = 0; return;
    case 0x01: { uint32_t q = v >> 32; for (int k = 0; k < 4; k++) cur.c[k] = v >> 8 * k; memcpy(&cur.q, &q, 4); gr[1] = v; return; }
    case 0x02: { uint32_t a = (uint32_t)v & ~0xFFu, b = v >> 32 & ~0xFFu; memcpy(&cur.s, &a, 4); memcpy(&cur.t, &b, 4); return; }
    case 0x03: cur.u = v & 0x3FFF; cur.v = v >> 16 & 0x3FFF; return;
    case 0x04: case 0x0C: cur.x = v & 0xFFFF; cur.y = v >> 16 & 0xFFFF; cur.z = v >> 32 & 0xFFFFFF; cur.fog = v >> 56; vertex(r == 4); return;
    case 0x05: case 0x0D: cur.x = v & 0xFFFF; cur.y = v >> 16 & 0xFFFF; cur.z = v >> 32; vertex(r == 5); return;
    case 0x0A: cur.fog = v >> 56; return;
    case 0x06: case 0x07: gr[r] = v; load_clut(v); return;
    case 0x16: case 0x17: {
        uint64_t m = 0xFFFFFFE003F00000ull;              /* TEX2: PSM and the palette fields */
        gr[r - 0x10] = (gr[r - 0x10] & ~m) | (v & m);
        load_clut(gr[r - 0x10]);
        return;
    }
    case 0x53: {
        gr[r] = v;
        uint64_t bb = gr[0x50], tp = gr[0x51];
        memset(&tx, 0, sizeof tx);
        tx.w = gr[0x52] & 0xFFF; tx.h = gr[0x52] >> 32 & 0xFFF;
        tx.x0 = tp >> 32 & 0x7FF; tx.y0 = tp >> 48 & 0x7FF;
        tx.bp = bb >> 32 & 0x3FFF; tx.bw = bb >> 48 & 63; tx.psm = bb >> 56 & 63;
        if ((v & 3) == 0) tx.on = tx.w && tx.h;
        else if ((v & 3) == 2)
            for (uint32_t y = 0; y < tx.h; y++) for (uint32_t x = 0; x < tx.w; x++)
                wr(tx.psm, tx.bp, tx.bw, tx.x0 + x, tx.y0 + y,
                   rd(bb >> 24 & 63, bb & 0x3FFF, bb >> 16 & 63, (tp & 0x7FF) + x, (tp >> 16 & 0x7FF) + y));
        return;
    }
    default: gr[r] = v;
    }
}

/* ================================================================== GIF */
typedef struct { uint64_t regs; uint32_t loop, nreg, i, flg, eop, active; float q; } Gif;
static Gif gif[4];
static uint32_t gifq(Gif *g, const uint8_t *p, uint32_t n)   /* n quadwords; stops after a packet's end; returns the number used */
{
    uint32_t k = 0;
    for (; k < n; k++, p += 16) {
        Q q;
        memcpy(&q, p, 16);
        if (!g->active) {
            g->loop = q.w[0] & 0x7FFF; g->eop = q.w[0] >> 15 & 1; g->flg = q.w[1] >> 26 & 3; g->nreg = q.w[1] >> 28;
            if (!g->nreg) g->nreg = 16;
            g->regs = q.d[1]; g->i = 0; cur.q = 1.0f;
            if (g->loop && g->flg == 0 && (q.w[1] >> 14 & 1)) gsreg(0, q.w[1] >> 15 & 0x7FF);
            g->active = g->loop != 0;
            if (!g->active && g->eop) return k + 1;
            continue;
        }
        if (g->flg == 0) {
            uint32_t r = g->regs >> 4 * g->i & 15;
            switch (r) {
            case 1: for (int j = 0; j < 4; j++) cur.c[j] = q.b[4 * j]; break;
            case 2: { uint32_t a = q.w[0] & ~0xFFu, b = q.w[1] & ~0xFFu; memcpy(&cur.s, &a, 4); memcpy(&cur.t, &b, 4); cur.q = q.f[2]; break; }
            case 3: cur.u = q.w[0] & 0x3FFF; cur.v = q.w[1] & 0x3FFF; break;
            case 4: case 12: cur.x = q.w[0] & 0xFFFF; cur.y = q.w[1] & 0xFFFF; cur.z = q.w[2] >> 4 & 0xFFFFFF; cur.fog = q.w[3] >> 4 & 255;
                vertex(!(q.w[3] >> 15 & 1) && r == 4); break;
            case 5: case 13: cur.x = q.w[0] & 0xFFFF; cur.y = q.w[1] & 0xFFFF; cur.z = q.w[2]; vertex(!(q.w[3] >> 15 & 1) && r == 5); break;
            case 10: cur.fog = q.w[3] >> 4 & 255; break;
            case 14: gsreg(q.w[2] & 0xFF, q.d[0]); break;
            case 15: break;
            default: gsreg(r, q.d[0]);
            }
            if (++g->i == g->nreg) { g->i = 0; if (!--g->loop) g->active = 0; }
        } else if (g->flg == 1) {
            for (int h = 0; h < 2 && g->active; h++) {
                uint32_t r = g->regs >> 4 * g->i & 15;
                if (r != 15 && r != 14) gsreg(r, q.d[h]);
                if (++g->i == g->nreg) { g->i = 0; if (!--g->loop) g->active = 0; }
            }
        } else { image(p, 16); if (!--g->loop) g->active = 0; }
        if (!g->active && g->eop) return k + 1;
    }
    return k;
}
static void xgkick(uint32_t a)
{
    st.xgkick++;
    gif[1].active = 0;
    for (uint32_t n = 0; n < 1024;) {
        a &= 0x3FF;
        uint32_t left = 1024 - a, u = gifq(&gif[1], vum + 16 * a, left);
        n += u; a += u;
        if (!gif[1].active && gif[1].eop) return;
        if (!u) return;
    }
}

/* ================================================================== VU1 */
static Q vf[32], acc;
static uint32_t vi[16], ireg, qreg, preg, clipf, rreg;
static struct { uint32_t t, mac; } mq[8];                /* FMAC flags in flight: visible 4 cycles after issue */
static struct { uint32_t t, clip; } cq[8];
static uint32_t mqn, cqn, macv, clipv, cyc, qt, qnew, qbusy, pt, pnew, pbusy, vft[32][4], vit[16], statf;
static inline float U(uint32_t x) { float f; memcpy(&f, &x, 4); return f; }
static inline uint32_t B(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static uint32_t cl(uint32_t x)
{
    uint32_t e = x >> 23 & 255;
    return e == 0 ? x & 0x80000000u : e == 255 ? (x & 0x80000000u) | 0x7F7FFFFF : x;
}
static void settle(void)                                 /* flags and Q whose time has come */
{
    while (mqn && (int32_t)(cyc - mq[0].t) >= 4) { macv = mq[0].mac; memmove(mq, mq + 1, --mqn * sizeof *mq); }
    while (cqn && (int32_t)(cyc - cq[0].t) >= 4) { clipv = cq[0].clip; memmove(cq, cq + 1, --cqn * sizeof *cq); }
    if (qbusy && (int32_t)(cyc - qt) >= 0) { qreg = qnew; qbusy = 0; }
    if (pbusy && (int32_t)(cyc - pt) >= 0) { preg = pnew; pbusy = 0; }
}
static void need(int r, unsigned m) { for (int k = 0; r && k < 4; k++) if ((m & (8u >> k)) && (int32_t)(vft[r][k] - cyc) > 0) cyc = vft[r][k]; }

/* the upper instruction: reads into *d what it writes; returns the destination (-1 none, 32 ACC) */
static int upper(uint32_t w, Q *d, unsigned *mask, int stall)
{
    unsigned op = w & 63, dest = w >> 21 & 15, ft = w >> 16 & 31, fs = w >> 11 & 31, fd = w >> 6 & 31, bc = w & 3;
    unsigned x = op >= 60 ? 64 + ((w >> 6 & 31) << 2 | bc) : op;
    int kind = -1, toacc = op >= 60, src = 0;            /* kind 0 add 1 sub 2 madd 3 msub 4 max 5 mini 6 mul; src 0 ft 1 bc 2 q 3 i */
    *mask = dest;
    if (op < 28 && op != 24 + 4) { kind = (int)(op >> 2); src = 1; }
    if (op < 60) switch (op) {
    case 28: kind = 6; src = 2; break; case 29: kind = 4; src = 3; break; case 30: kind = 6; src = 3; break; case 31: kind = 5; src = 3; break;
    case 32: kind = 0; src = 2; break; case 33: kind = 2; src = 2; break; case 34: kind = 0; src = 3; break; case 35: kind = 2; src = 3; break;
    case 36: kind = 1; src = 2; break; case 37: kind = 3; src = 2; break; case 38: kind = 1; src = 3; break; case 39: kind = 3; src = 3; break;
    case 40: kind = 0; break; case 41: kind = 2; break; case 42: kind = 6; break; case 43: kind = 4; break;
    case 44: kind = 1; break; case 45: kind = 3; break; case 47: kind = 5; break;
    } else {
        unsigned y = x - 64;
        static const signed char bcop[8] = {0, 1, 2, 3, -1, -1, 6, -1};
        if (y < 32 && bcop[y >> 2] >= 0) { kind = bcop[y >> 2]; src = 1; }
        switch (y) {
        case 28: kind = 6; src = 2; break; case 30: kind = 6; src = 3; break;
        case 32: kind = 0; src = 2; break; case 33: kind = 2; src = 2; break; case 34: kind = 0; src = 3; break; case 35: kind = 2; src = 3; break;
        case 36: kind = 1; src = 2; break; case 37: kind = 3; src = 2; break; case 38: kind = 1; src = 3; break; case 39: kind = 3; src = 3; break;
        case 40: kind = 0; break; case 41: kind = 2; break; case 42: kind = 6; break; case 44: kind = 1; break; case 45: kind = 3; break;
        case 47: case 48: return -1;
        case 16: case 17: case 18: case 19: case 20: case 21: case 22: case 23: case 29: {      /* ITOF, FTOI, ABS: fs -> ft */
            if (stall) { need((int)fs, dest); return -1; }
            static const float sc[4] = {1, 16, 4096, 32768};
            for (int k = 0; k < 4; k++) {
                uint32_t s = vf[fs].w[k];
                if (y == 29) d->w[k] = s & 0x7FFFFFFF;
                else if (y < 20) d->f[k] = (float)(int32_t)s / sc[y & 3];
                else { double v = (double)U(cl(s)) * sc[y & 3]; d->w[k] = v >= 2147483647.0 ? 0x7FFFFFFF : v <= -2147483648.0 ? 0x80000000u : (uint32_t)(int32_t)v; }
            }
            return (int)ft;
        }
        case 31:                                         /* CLIP */
            if (stall) { need((int)fs, 14); need((int)ft, 1); return -1; }
            {
                float wv = fabsf(U(cl(vf[ft].w[3])));
                uint32_t f = 0;
                for (int k = 0; k < 3; k++) { float v = U(cl(vf[fs].w[k])); if (v > wv) f |= 1u << 2 * k; if (v < -wv) f |= 2u << 2 * k; }
                clipf = (clipf << 6 | f) & 0xFFFFFF;
                if (cqn == 8) { clipv = cq[0].clip; memmove(cq, cq + 1, --cqn * sizeof *cq); }
                cq[cqn].t = cyc; cq[cqn++].clip = clipf;
            }
            return -1;
        case 46: kind = 7; break;                        /* OPMULA */
        }
    }
    if (op == 46) kind = 8;                              /* OPMSUB */
    if (kind < 0) { if (!stall && !st.unknown++) LOG("gs_ref: VU1 upper %08x\n", w); return -1; }
    if (stall) { need((int)fs, kind >= 7 ? 14 : dest); if (src == 0) need((int)ft, kind >= 7 ? 14 : dest); if (src == 1) need((int)ft, 8u >> bc); return -1; }
    uint32_t mac = 0;
    if (kind >= 7) { dest = 14; *mask = 14; }
    for (int k = 0; k < 4; k++) {
        if (!(dest & (8u >> k))) continue;
        int k1 = (k + 1) % 3, k2 = (k + 2) % 3;
        uint32_t sb = vf[fs].w[kind >= 7 ? k1 : k];
        uint32_t tb = kind >= 7 ? vf[ft].w[k2] : src == 0 ? vf[ft].w[k] : src == 1 ? vf[ft].w[bc] : src == 2 ? qreg : ireg;
        if (kind == 4 || kind == 5) {                    /* MAX, MINI: bit patterns */
            int32_t a = (int32_t)sb, b = (int32_t)tb, gt = (a < 0 && b < 0) ? a < b : a > b;
            d->w[k] = (kind == 4) == gt ? sb : tb;
            continue;
        }
        float s = U(cl(sb)), t = U(cl(tb)), a = U(cl(acc.w[k])), r;
        switch (kind) {
        case 0: r = s + t; break;
        case 1: r = s - t; break;
        case 2: { volatile float p = s * t; r = a + U(cl(B(p))); break; }
        case 3: case 8: { volatile float p = s * t; r = a - U(cl(B(p))); break; }
        default: r = s * t;
        }
        d->w[k] = cl(B(r));
        if (!(d->w[k] & 0x7FFFFFFF)) mac |= 1u << (3 - k);
        if (d->w[k] >> 31) mac |= 16u << (3 - k);
    }
    if (kind != 4 && kind != 5) {
        if (mqn == 8) { macv = mq[0].mac; memmove(mq, mq + 1, --mqn * sizeof *mq); }
        mq[mqn].t = cyc; mq[mqn++].mac = mac;
        statf = (statf & 0xFC0) | ((mac & 15) != 0) | ((mac & 0xF0) != 0) << 1;
        statf |= (statf & 0x3F) << 6;
    }
    return toacc ? 32 : (int)fd;
}

static uint32_t efu(unsigned y, unsigned fs, unsigned fsf, uint32_t *lat)
{
    double x = U(cl(vf[fs].w[0])), yv = U(cl(vf[fs].w[1])), z = U(cl(vf[fs].w[2])), w = U(cl(vf[fs].w[3])), s = U(cl(vf[fs].w[fsf])), r = 0;
    switch (y) {
    case 112: r = x * x + yv * yv + z * z; *lat = 11; break;                   /* ESADD */
    case 113: r = 1 / (x * x + yv * yv + z * z); *lat = 18; break;             /* ERSADD */
    case 114: r = sqrt(x * x + yv * yv + z * z); *lat = 18; break;             /* ELENG */
    case 115: r = 1 / sqrt(x * x + yv * yv + z * z); *lat = 24; break;         /* ERLENG */
    case 116: r = atan2(yv, x); *lat = 54; break;
    case 117: r = atan2(z, x); *lat = 54; break;
    case 118: r = x + yv + z + w; *lat = 12; break;                            /* ESUM */
    case 120: r = sqrt(fabs(s)); *lat = 12; break;
    case 121: r = 1 / sqrt(fabs(s)); *lat = 18; break;
    case 122: r = 1 / s; *lat = 12; break;
    case 124: r = sin(s); *lat = 29; break;
    case 125: r = atan(s); *lat = 54; break;
    case 126: r = exp(-s); *lat = 44; break;
    }
    return cl(B((float)r));
}

static uint32_t vu_pc;
static uint32_t itop_, top_;
static void vu1_run(uint32_t pc)
{
    uint32_t start = pc, brk = 0, target = 0, eb = 0, prev_vi = 0, prev_old = 0;
    if (!gsr_draw) return;                               /* programs only draw: what they leave behind is sent again each frame */
    if (gsr_on_run) gsr_on_run(pc, vum, vup, top_);
    st.prog[pc & 2047]++;
    prog_now = pc & 2047;
    vf[0].w[0] = vf[0].w[1] = vf[0].w[2] = 0; vf[0].f[3] = 1.0f;
    for (int guard = 0; guard < 200000; guard++) {
        uint32_t lo, up;
        memcpy(&lo, vup + 8 * (pc & 2047), 4); memcpy(&up, vup + 8 * (pc & 2047) + 4, 4);
        cyc++;
        Q ud, ld;
        unsigned um = 0, lm = 0;
        int u, l = -1, wvi = 0;
        uint32_t wv = 0;
        int isI = up >> 31;
        upper(up, &ud, &um, 1);
        unsigned dest = lo >> 21 & 15, ft = lo >> 16 & 31, fs = lo >> 11 & 31, is = fs & 15, it = ft & 15, id = lo >> 6 & 15, op = lo >> 25;
        unsigned y = op == 0x40 && (lo & 63) >= 60 ? (lo >> 6 & 31) << 2 | (lo & 3) : 0;
        if (!isI) {                                      /* stalls of the lower instruction */
            if (op == 1) need((int)fs, dest);
            if (op == 0x40 && (lo & 63) >= 60) {
                if (y == 48 || y == 49 || y == 53 || y == 55) need((int)fs, y == 49 ? 15 : dest);
                if (y == 56) { need((int)fs, 8u >> (lo >> 21 & 3)); need((int)ft, 8u >> (lo >> 23 & 3)); }
                if (y == 57) need((int)ft, 8u >> (lo >> 23 & 3));
                if (y == 58) { need((int)fs, 8u >> (lo >> 21 & 3)); need((int)ft, 8u >> (lo >> 23 & 3)); }
                if (y == 60) need((int)fs, 8u >> (lo >> 21 & 3));
                if (y >= 112) need((int)fs, 15);
                if ((y == 56 || y == 57 || y == 58 || y == 59) && qbusy && (int32_t)(qt - cyc) > 0) cyc = qt;
                if ((y == 123 || y >= 112) && pbusy && (int32_t)(pt - cyc) > 0) cyc = pt;
            }
        }
        settle();
        uint32_t vis[16];
        memcpy(vis, vi, sizeof vis);
        u = upper(up, &ud, &um, 0);
        uint32_t nbrk = 0, ntarget = 0;
        if (isI) ireg = lo;                              /* visible to the next instruction: the upper one has read I already */
        else {
            int32_t i11 = (int32_t)(lo << 21) >> 21;
            uint32_t bs = is == prev_vi && prev_vi ? prev_old : vi[is], bt = it == prev_vi && prev_vi ? prev_old : vi[it];
#define MEM(a) (vum + 16 * ((a) & 0x3FF))
#define SETI(r, v) do { wvi = (int)(r); wv = (v) & 0xFFFF; } while (0)
            switch (op) {
            case 0x00: memcpy(&ld, MEM(vi[is] + (uint32_t)i11), 16); l = (int)ft; lm = dest; break;
            case 0x01: for (int k = 0; k < 4; k++) if (dest & (8u >> k)) memcpy(MEM(vi[it] + (uint32_t)i11) + 4 * k, &vf[fs].w[k], 4); break;
            case 0x04: for (int k = 0; k < 4; k++) if (dest & (8u >> k)) { uint32_t v; memcpy(&v, MEM(vi[is] + (uint32_t)i11) + 4 * k, 4); SETI(it, v); } break;
            case 0x05: for (int k = 0; k < 4; k++) if (dest & (8u >> k)) memcpy(MEM(vi[is] + (uint32_t)i11) + 4 * k, &vi[it], 4); break;
            case 0x08: SETI(it, vi[is] + ((lo >> 10 & 0x7800) | (lo & 0x7FF))); break;
            case 0x09: SETI(it, vi[is] - ((lo >> 10 & 0x7800) | (lo & 0x7FF))); break;
            case 0x10: SETI(1, clipv == (lo & 0xFFFFFF)); break;
            case 0x11: clipf = clipv = lo & 0xFFFFFF; cqn = 0; break;
            case 0x12: SETI(1, (clipv & lo & 0xFFFFFF) != 0); break;
            case 0x13: SETI(1, ((clipv | lo) & 0xFFFFFF) == 0xFFFFFF); break;
            case 0x14: SETI(it, statf == ((lo >> 10 & 0x800) | (lo & 0x7FF))); break;
            case 0x15: statf = (statf & 0x3F) | (((lo >> 10 & 0x800) | (lo & 0x7FF)) & 0xFC0); break;
            case 0x16: SETI(it, statf & ((lo >> 10 & 0x800) | (lo & 0x7FF))); break;
            case 0x17: SETI(it, statf | ((lo >> 10 & 0x800) | (lo & 0x7FF))); break;
            case 0x18: SETI(it, macv == vi[is]); break;
            case 0x1A: SETI(it, macv & vi[is]); break;
            case 0x1B: SETI(it, macv | vi[is]); break;
            case 0x1C: SETI(it, clipv & 0xFFF); break;
            case 0x20: nbrk = 1; ntarget = pc + 1 + (uint32_t)i11; break;
            case 0x21: nbrk = 1; ntarget = pc + 1 + (uint32_t)i11; SETI(it, pc + 2); break;
            case 0x24: nbrk = 1; ntarget = bs; break;
            case 0x25: nbrk = 1; ntarget = bs; SETI(it, pc + 2); break;
            case 0x28: nbrk = (bs & 0xFFFF) == (bt & 0xFFFF); ntarget = pc + 1 + (uint32_t)i11; break;
            case 0x29: nbrk = (bs & 0xFFFF) != (bt & 0xFFFF); ntarget = pc + 1 + (uint32_t)i11; break;
            case 0x2C: nbrk = (int16_t)bs < 0; ntarget = pc + 1 + (uint32_t)i11; break;
            case 0x2D: nbrk = (int16_t)bs > 0; ntarget = pc + 1 + (uint32_t)i11; break;
            case 0x2E: nbrk = (int16_t)bs <= 0; ntarget = pc + 1 + (uint32_t)i11; break;
            case 0x2F: nbrk = (int16_t)bs >= 0; ntarget = pc + 1 + (uint32_t)i11; break;
            case 0x40: switch (lo & 63) {
                case 48: SETI(id, vi[is] + vi[it]); break;
                case 49: SETI(id, vi[is] - vi[it]); break;
                case 50: SETI(it, vi[is] + (uint32_t)((int32_t)(lo << 21) >> 27)); break;
                case 52: SETI(id, vi[is] & vi[it]); break;
                case 53: SETI(id, vi[is] | vi[it]); break;
                default: switch (y) {
                    case 48: ld = vf[fs]; l = (int)ft; lm = dest; break;                                       /* MOVE */
                    case 49: for (int k = 0; k < 4; k++) ld.w[k] = vf[fs].w[(k + 1) & 3]; l = (int)ft; lm = dest; break;  /* MR32 */
                    case 52: memcpy(&ld, MEM(vi[is]), 16); l = (int)ft; lm = dest; SETI(is, vi[is] + 1); break;   /* LQI */
                    case 53: for (int k = 0; k < 4; k++) if (dest & (8u >> k)) memcpy(MEM(vi[it]) + 4 * k, &vf[fs].w[k], 4); SETI(it, vi[it] + 1); break;
                    case 54: { uint32_t a = (vi[is] - 1) & 0xFFFF; memcpy(&ld, MEM(a), 16); l = (int)ft; lm = dest; SETI(is, a); break; }
                    case 55: { uint32_t a = (vi[it] - 1) & 0xFFFF; for (int k = 0; k < 4; k++) if (dest & (8u >> k)) memcpy(MEM(a) + 4 * k, &vf[fs].w[k], 4); SETI(it, a); break; }
                    case 56: case 57: case 58: {
                        uint32_t s = cl(vf[fs].w[lo >> 21 & 3]), t = cl(vf[ft].w[lo >> 23 & 3]);
                        if (y == 57) qnew = B(sqrtf(fabsf(U(t))));
                        else if (!(t & 0x7FFFFFFF)) qnew = ((s ^ t) & 0x80000000u) | 0x7F7FFFFF;
                        else qnew = cl(B(y == 56 ? U(s) / U(t) : U(s) / sqrtf(fabsf(U(t)))));
                        qbusy = 1; qt = cyc + (y == 58 ? 13 : 7);
                        break;
                    }
                    case 59: break;                                                                            /* WAITQ: stalled above */
                    case 60: SETI(it, vf[fs].w[lo >> 21 & 3]); break;                                          /* MTIR */
                    case 61: for (int k = 0; k < 4; k++) ld.w[k] = (uint32_t)(int32_t)(int16_t)vi[is]; l = (int)ft; lm = dest; break;
                    case 62: for (int k = 0; k < 4; k++) if (dest & (8u >> k)) { uint32_t v; memcpy(&v, MEM(vi[is]) + 4 * k, 4); SETI(it, v); } break;
                    case 63: for (int k = 0; k < 4; k++) if (dest & (8u >> k)) memcpy(MEM(vi[is]) + 4 * k, &vi[it], 4); break;
                    case 64: case 65: case 66: case 67:                                                        /* RNEXT RGET RINIT RXOR */
                        if (y == 66) rreg = (vf[fs].w[lo >> 21 & 3] & 0x7FFFFF) | 0x3F800000;
                        else if (y == 67) rreg = ((rreg ^ vf[fs].w[lo >> 21 & 3]) & 0x7FFFFF) | 0x3F800000;
                        else {
                            if (y == 64) rreg = ((rreg << 1 | ((rreg >> 4 ^ rreg >> 22) & 1)) & 0x7FFFFF) | 0x3F800000;
                            for (int k = 0; k < 4; k++) ld.w[k] = rreg;
                            l = (int)ft; lm = dest;
                        }
                        break;
                    case 100: for (int k = 0; k < 4; k++) ld.w[k] = preg; l = (int)ft; lm = dest; break;       /* MFP */
                    case 104: SETI(it, top_); break;
                    case 105: SETI(it, itop_); break;
                    case 108: xgkick(vi[is]); break;
                    case 123: break;                                                                           /* WAITP */
                    default:
                        if (y >= 112) { uint32_t lat = 12; pnew = efu(y, fs, lo >> 21 & 3, &lat); pbusy = 1; pt = cyc + lat; break; }
                        if (!st.unknown++) LOG("gs_ref: VU1 lower %08x at %03x\n", lo, pc);
                    }
                }
                break;
            default: if (!st.unknown++) LOG("gs_ref: VU1 lower %08x at %03x\n", lo, pc);
            }
        }
        if (l > 0 && !(u == l)) for (int k = 0; k < 4; k++) if (lm & (8u >> k)) { vf[l].w[k] = ld.w[k]; vft[l][k] = cyc + 4; }
        if (u > 0) { Q *d = u == 32 ? &acc : &vf[u]; for (int k = 0; k < 4; k++) if (um & (8u >> k)) { d->w[k] = ud.w[k]; if (u < 32) vft[u][k] = cyc + 4; } }
        prev_vi = 0;
        if (wvi) {
            /* a branch right after an integer instruction still sees the old value; after a load or a flag test it waits */
            if (op != 0x04 && y != 62 && !(op >= 0x10 && op <= 0x1C)) { prev_vi = (uint32_t)wvi; prev_old = vi[wvi]; }
            vi[wvi] = wv;
        }
        if (eb == 1) { vu_pc = brk ? target : pc + 1; goto end; }      /* a jump with the E bit chooses where MSCNT goes on */
        eb = up >> 30 & 1;
        pc = brk ? target : pc + 1;
        brk = nbrk; target = ntarget;
    }
    LOG("gs_ref: the VU1 program at %03x does not end\n", start);
end:
    cyc += 16;                                           /* everything in flight arrives */
    settle();
}

/* ================================================================== VIF1 */
static struct { uint32_t cl, wl, base, ofst, tops, dbf, itops, mask, row[4], col[4], mode; } vif = {.cl = 1, .wl = 1};
static uint32_t *vbuf, *vsrc;                            /* words waiting, and where each came from */
static uint32_t vn, vcap;
static void vif_words(const void *p, uint32_t n, uint32_t from)
{
    if (vn + n > vcap) { vcap = (vn + n) * 2; vbuf = realloc(vbuf, vcap * 4); vsrc = realloc(vsrc, vcap * 4); }
    memcpy(vbuf + vn, p, n * 4);
    if (gsr_vif) for (uint32_t i = 0; i < n; i++) vsrc[vn + i] = from + 4 * i;
    vn += n;
}
static void start(uint32_t pc)
{
    top_ = vif.tops; itop_ = vif.itops;
    vif.dbf ^= 1;
    vif.tops = vif.base + (vif.dbf ? vif.ofst : 0);
    vu1_run(pc);
}
static void unpack(uint32_t code, const uint32_t *p)
{
    uint32_t vnn = code >> 26 & 3, vl = code >> 24 & 3, num = code >> 16 & 255, a = code & 0x3FF, usn = code >> 14 & 1, m = code >> 28 & 1;
    if (!num) num = 256;
    if (code >> 15 & 1) a += vif.tops;
    const uint8_t *s = (const uint8_t *)p;
    uint32_t cl_ = vif.cl ? vif.cl : 256, wl = vif.wl ? vif.wl : 256, c = 0;
    for (uint32_t i = 0; i < num; i++) {
        uint32_t v[4] = {0, 0, 0, 0};
        int have = wl <= cl_ || c < cl_;
        if (have) {
            if (vl == 3) { uint16_t h; memcpy(&h, s, 2); s += 2; v[0] = (h & 31) << 3; v[1] = (h >> 5 & 31) << 3; v[2] = (h >> 10 & 31) << 3; v[3] = (h >> 15) << 7; }
            else for (uint32_t k = 0; k <= vnn; k++) {
                if (vl == 0) { memcpy(&v[k], s, 4); s += 4; }
                else if (vl == 1) { uint16_t h; memcpy(&h, s, 2); s += 2; v[k] = usn ? h : (uint32_t)(int32_t)(int16_t)h; }
                else { v[k] = usn ? *s : (uint32_t)(int32_t)(int8_t)*s; s++; }
            }
            if (vnn == 0 && vl != 3) v[1] = v[2] = v[3] = v[0];
            if (vnn == 1) { v[2] = v[0]; v[3] = v[1]; }
        }
        uint8_t *d = vum + 16 * (a & 0x3FF);
        for (uint32_t k = 0; k < 4; k++) {
            uint32_t mm = m ? vif.mask >> (8 * (c < 3 ? c : 3) + 2 * k) & 3 : 0;
            if (mm == 3) continue;
            uint32_t x = mm == 1 ? vif.row[k] : mm == 2 ? vif.col[c < 3 ? c : 3] : v[k];
            if (mm == 0 && vif.mode && vl != 3) { x += vif.row[k]; if (vif.mode == 2) vif.row[k] = x; }
            memcpy(d + 4 * k, &x, 4);
        }
        a++;
        if (++c == wl) { c = 0; if (cl_ > wl) a += cl_ - wl; }
    }
}
static void vif_parse(void)
{
    uint32_t i = 0;
    while (i < vn) {
        uint32_t w = vbuf[i], cmd = w >> 24 & 0x7F, num = w >> 16 & 255, imm = w & 0xFFFF, n = 0;
        if (cmd == 0x20) n = 1;
        else if (cmd == 0x30 || cmd == 0x31) n = 4;
        else if (cmd == 0x4A) n = (num ? num : 256) * 2;
        else if (cmd == 0x50 || cmd == 0x51) n = (imm ? imm : 65536) * 4;
        else if (cmd >= 0x60) {
            uint32_t cnt = num ? num : 256, vnn = w >> 26 & 3, vl = w >> 24 & 3, cl_ = vif.cl ? vif.cl : 256, wl = vif.wl ? vif.wl : 256;
            if (wl > cl_) cnt = cl_ * (cnt / wl) + (cnt % wl < cl_ ? cnt % wl : cl_);
            n = ((vl == 3 ? 16 : (32 >> vl) * (vnn + 1)) * cnt + 31) / 32;
        }
        if (i + 1 + n > vn) break;
        const uint32_t *p = vbuf + i + 1;
        if (gsr_vif && w) {
            fprintf(gsr_vif, "%08x %08x tops %03x cl %u/%u:", vsrc[i], w, vif.tops, vif.cl, vif.wl);
            for (uint32_t k = 0; k < n && k < 24; k++) fprintf(gsr_vif, " %08x", p[k]);
            fprintf(gsr_vif, "%s\n", n > 24 ? " ..." : "");
        }
        switch (cmd) {
        case 0x00: case 0x06: case 0x07: case 0x10: case 0x11: case 0x13: break;
        case 0x01: vif.cl = imm & 255; vif.wl = imm >> 8; break;
        case 0x02: vif.ofst = imm & 0x3FF; vif.dbf = 0; vif.tops = vif.base; break;
        case 0x03: vif.base = imm & 0x3FF; break;
        case 0x04: vif.itops = imm & 0x3FF; break;
        case 0x05: vif.mode = imm & 3; break;
        case 0x14: case 0x15: start(imm); break;
        case 0x17: start(vu_pc); break;
        case 0x20: vif.mask = p[0]; break;
        case 0x30: memcpy(vif.row, p, 16); break;
        case 0x31: memcpy(vif.col, p, 16); break;
        case 0x4A: for (uint32_t k = 0; k < n; k++) memcpy(vup + ((imm * 8 + k * 4) & 0x3FFF), p + k, 4); break;
        case 0x50: case 0x51: for (uint32_t k = 0; k < n / 4;) { uint32_t u = gifq(&gif[2], (const uint8_t *)(p + 4 * k), n / 4 - k); if (!u) break; k += u; } break;
        default:
            if (cmd >= 0x60) unpack(w, p);
            else if (!st.unknown++) LOG("gs_ref: VIF code %08x\n", w);
        }
        i += 1 + n;
    }
    memmove(vbuf, vbuf + i, (vn - i) * 4);
    if (gsr_vif) memmove(vsrc, vsrc + i, (vn - i) * 4);
    vn -= i;
}

/* ================================================================== DMA */
static const uint8_t *qmem(uint32_t a)
{
    if ((a & 0x80000000u) || (a >> 28) == 7) return hle_spr + (a & 0x3FF0);
    a &= 0x1FFFFFF0;
    return a < hle_ram_end ? hle_ram + a : NULL;
}
static void send(int ch, uint32_t a, uint32_t n)
{
    const uint8_t *p = qmem(a);
    if (!p || !n) return;
    if (ch == 1) vif_words(p, n * 4, a);
    else for (uint32_t k = 0; k < n;) { uint32_t u = gifq(&gif[3], p + 16 * k, n - k); if (!u) break; k += u; }
}
void gsr_dma(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr)
{
    int mode = chcr >> 2 & 3, tte = chcr >> 6 & 1, asp = 0;
    uint32_t ret[2];
    if (gsr_vif) fprintf(gsr_vif, "dma %d chcr %x madr %08x qwc %x tadr %08x\n", ch, chcr, madr, qwc, tadr);
    if (ch == 1 && !(chcr & 1)) return;                  /* VIF1 -> memory */
    send(ch, madr, qwc);
    if (mode == 1)
        for (int guard = 0; guard < 200000; guard++) {
            const uint8_t *t = qmem(tadr);
            if (!t) break;
            uint32_t w[4], tadr0 = tadr;
            memcpy(w, t, 16);
            uint32_t n = w[0] & 0xFFFF, id = w[0] >> 28 & 7, a = w[1], data = tadr + 16;
            int end = 0;
            switch (id) {
            case 0: data = a; end = 1; break;
            case 1: tadr = data + 16 * n; break;
            case 2: tadr = a; break;
            case 3: case 4: data = a; tadr += 16; break;
            case 5: if (asp < 2) ret[asp++] = data + 16 * n; tadr = a; break;
            case 6: if (asp) tadr = ret[--asp]; else end = 1; break;
            default: end = 1;
            }
            if (tte && ch == 1) vif_words(w + 2, 2, tadr0 + 8);
            send(ch, data, n);
            if (end || ((w[0] >> 31) && (chcr & 0x80))) break;
        }
    if (ch == 1) { prog_now = 0; vif_parse(); prog_now = 0; }
}

/* ================================================================== output */
void gsr_shot(const char *file)
{
    uint64_t fb = 0, ds = 0, pm = hle_mem_read(NULL, 0x12000000, 8);
    int c2 = (pm & 2) != 0;
    fb = hle_mem_read(NULL, c2 ? 0x12000090 : 0x12000070, 8);
    ds = hle_mem_read(NULL, c2 ? 0x120000A0 : 0x12000080, 8);
    uint32_t bp = (fb & 0x1FF) * 32, bw = fb >> 9 & 63, psm = fb >> 15 & 31, x0 = fb >> 32 & 0x7FF, y0 = fb >> 43 & 0x7FF;
    uint32_t w = ((ds >> 32 & 0xFFF) + 1) / ((ds >> 23 & 15) + 1), h = (ds >> 44 & 0x7FF) + 1;
    LOG("gs_ref: %s: PMODE %llx DISPFB bp %x bw %u psm %u at %u,%u size %ux%u; FRAME %llx ZBUF %llx\n", file, (unsigned long long)pm, bp, bw, psm, x0, y0, w, h,
        (unsigned long long)gr[0x4C], (unsigned long long)gr[0x4E]);
    if (!w || w > 1024) w = 512;
    if (!h || h > 300) h = 256;                          /* interlaced: DISPLAY counts both fields */
    FILE *f = fopen(file, "wb");
    if (!f) return;
    fprintf(f, "P6 %u %u 255\n", w, h);
    for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
        uint32_t v = rd((int)psm, bp, bw, x0 + x, y0 + y);
        if (bpp((int)psm) == 16) v = (v & 31) << 3 | (v >> 5 & 31) << 11 | (v >> 10 & 31) << 19;
        fputc(v & 255, f); fputc(v >> 8 & 255, f); fputc(v >> 16 & 255, f);
    }
    fclose(f);
}
void gsr_vram(const char *file) { FILE *f = fopen(file, "wb"); if (f) { fwrite(gsm, 1, sizeof gsm, f); fclose(f); } }
void gsr_stats(void)
{
    LOG("gs_ref: prims %u/%u/%u/%u/%u/%u/%u, drawn triangles %u, pixels %llu, XGKICK %u, image bytes %u; programs", st.prims[0], st.prims[1], st.prims[2],
        st.prims[3], st.prims[4], st.prims[5], st.prims[6], st.tris, (unsigned long long)st.pix, st.xgkick, st.img);
    for (int i = 0; i < 2048; i++) if (st.prog[i]) LOG(" %03x:%u", i, st.prog[i]);
    LOG("\n");
    if (gsr_census)
        for (uint32_t i = 0; i < ncen; i++)
            LOG("census %03x prim %03x tex %05llx clamp %llx filter %03llx test %05llx alpha %llx frame %llx zbuf %llx: %u\n", cen[i].prog, cen[i].prim,
                (unsigned long long)cen[i].tex, (unsigned long long)cen[i].clamp, (unsigned long long)cen[i].tex1, (unsigned long long)cen[i].test,
                (unsigned long long)cen[i].alpha, (unsigned long long)cen[i].frame, (unsigned long long)cen[i].zbuf, cen[i].n);
    ncen = 0;
    uint32_t u = st.unknown;
    memset(&st, 0, sizeof st);
    st.unknown = u;
}
