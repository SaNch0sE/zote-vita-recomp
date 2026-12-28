/* zoe_draw_host.c - zoe_draw.c's draws with the reference's pixels (gs_ref.c), to compare the two pictures. */
#include <math.h>
#include "hle.h"
#include "zoe_draw.h"
#include "gs_ref.h"

uint8_t *zd_gsm = gsm;

static void emit(const GsrState *g, const ZdOut *const *o, int n)
{
    GsrVert v[3];
    for (int i = 0; i < n; i++) {
        float q = 1 / o[i]->clip[3], z = o[i]->clip[2] * q;
        v[i].s = o[i]->s; v[i].t = o[i]->t; v[i].q = o[i]->q;
        v[i].x = (int32_t)(o[i]->clip[0] * q * 16); v[i].y = (int32_t)(o[i]->clip[1] * q * 16);
        v[i].z = z <= 0 ? 0 : z >= 4294967040.f ? 0xFFFFFFFFu : (uint32_t)z;
        for (int k = 0; k < 4; k++) v[i].c[k] = (uint8_t)(int32_t)o[i]->c[k];
        v[i].fog = (int)o[i]->fog;
    }
    gsr_prim(g, v, n);
}

/* distance to a plane of the view: x, y within 7 times the screen (the GS's own limit is 8), z not in front of the near one */
static float dist(const ZdOut *o, const ZdDraw *d, int p)
{
    static const float A[3] = {256, 128, 8384512}, B[3] = {2048, 2048, 8388608};
    const float *a = d->to_clip ? d->k->m[0x3B] : A, *b = d->to_clip ? d->k->m[0x3C] : B, w = o->clip[3];
    if (p == 4) return (o->clip[2] - b[2] * w) / a[2] + w;
    float c = (o->clip[p >> 1] - b[p >> 1] * w) / a[p >> 1];
    return 7 * w + ((p & 1) ? -c : c);
}
static void mix(ZdOut *r, const ZdOut *a, const ZdOut *b, float t)
{
    /* s, t, q are over w: linear in clip space only times w */
    float wa = a->clip[3], wb = b->clip[3];
    for (int k = 0; k < 4; k++) { r->clip[k] = a->clip[k] + (b->clip[k] - a->clip[k]) * t; r->c[k] = a->c[k] + (b->c[k] - a->c[k]) * t; }
    r->fog = a->fog + (b->fog - a->fog) * t;
    float w = r->clip[3];
    r->s = (a->s * wa + (b->s * wb - a->s * wa) * t) / w; r->t = (a->t * wa + (b->t * wb - a->t * wa) * t) / w;
    r->q = (a->q * wa + (b->q * wb - a->q * wa) * t) / w;
}

/* --draw 2: textures as the Vita gets them against the reference's memory, pixel by pixel */
int zd_check;
static uint32_t unseen;
static uint32_t bad_tex, good_tex, different[2];
static void check_texture(uint64_t t, ZdRect r)
{
    uint32_t w = r.w, h = r.h;
    static uint8_t px[1024 * 1024 * 4];
    static struct { uint64_t t; uint32_t v, h; } seen[4096];
    int psm = t >> 20 & 63;
    ZdBlocks at;
    uint32_t n = psm == 0x13 ? w : psm == 0x14 ? w / 2 : 4 * w, v = zd_tex_version(t, r, &at), sum = 0;
    static struct { uint64_t t; uint32_t v; } kinds[2][16384];
    if (psm == 0x13 || psm == 0x14) v ^= zd_palette_version(t) * 0x9E3779B1u;
    for (int k = 0; k < 2; k++) {                        /* how many different ones: texels, palettes */
        uint64_t key = k ? t >> 37 : (t & 0x3FFFFFFFFull) | ((uint64_t)(r.x ^ r.y << 10) << 34 ^ (uint64_t)(w ^ h << 11) << 41);
        uint32_t ver = k ? zd_palette_version(t) : zd_tex_version(t, r, &at), s = (uint32_t)((key ^ (uint64_t)ver << 24) * 0x9E3779B97F4A7C15ull >> 50);
        if (kinds[k][s].t != key || kinds[k][s].v != ver) { kinds[k][s].t = key; kinds[k][s].v = ver; different[k]++; }
    }
    if (w > 1024 || h > 1024) return;
    zd_tex_read(t, r, px, n);
    for (uint32_t i = 0; i < n * h; i++) sum = sum * 31 + px[i];
    uint32_t pal[256], k = psm == 0x13 || psm == 0x14 ? zd_palette(t, pal) : 0;
    for (uint32_t i = 0; i < k; i++) sum = sum * 31 + pal[i];
    uint32_t slot = (uint32_t)(((t ^ h ^ (uint64_t)r.x << 40 ^ (uint64_t)r.y << 50) * 0x9E3779B97F4A7C15ull) >> 52);
    int wraps = (t & 0x3FFF) + n * (r.y + h) / 256 > 0x4000 || at.at + at.n >= 0x4000;      /* declared larger than it is: the rest is the frame buffer */
    if (!wraps && seen[slot].t == (t ^ (uint64_t)r.x << 36 ^ (uint64_t)r.y << 46) && seen[slot].v == v && seen[slot].h != sum) { if (!bad_tex++) LOG("zoe_draw: texture %llx (%ux%u) changed without a new version\n", (unsigned long long)t, w, h); }
    else good_tex++;
    seen[slot].t = t ^ (uint64_t)r.x << 36 ^ (uint64_t)r.y << 46; seen[slot].v = v; seen[slot].h = sum;
    zd_settle();
    for (uint32_t y = 0; y < h; y += 3) for (uint32_t x = y % 5; x < w; x += 5) {
        uint32_t a = gsr_texel_index(t, r.x + x, r.y + y), b = psm == 0x13 ? px[y * n + x] : psm == 0x14 ? px[y * n + x / 2] >> 4 * (x & 1) & 15 : a;
        if (a != b) { if (!bad_tex++) LOG("zoe_draw: texture %llx wrong at %u,%u: %x, not %x\n", (unsigned long long)t, x, y, b, a); return; }
    }
}
void zd_check_report(void) { LOG("zoe_draw: draws that change nothing %u\n", unseen); if (zd_check) LOG("zoe_draw: textures checked %u, wrong %u; different texels %u, palettes %u\n", good_tex, bad_tex, different[0], different[1]); }

static uint32_t uploads_seen;
static uint8_t kept[ZD_SHELVES][ZD_SHELF_BYTES] __attribute__((aligned(16)));
static uint32_t kept_n[ZD_SHELVES];
void *zd_be_alloc(uint32_t k, uint32_t size)
{
    size = (size + 15) & ~15u;
    if (kept_n[k] + size > ZD_SHELF_BYTES) return NULL;
    kept_n[k] += size;
    return kept[k] + kept_n[k] - size;
}
void zd_be_alloc_reset(uint32_t k, int wait) { (void)wait; kept_n[k] = 0; }
void zd_be_sprites(const ZdDraw *d, const ZdSprite *s, uint32_t n, int on)      /* one after the other */
{
    (void)on;
    static const uint16_t idx[6] = {0, 1, 2, 2, 1, 3};
    ZdConst k = *d->k;
    ZdDraw e = *d;
    e.k = &k;
    for (; n; n--, s++) {
        ZdVertF q[4];
        memcpy(k.m[1], s->m, 64);
        for (int i = 0; i < 4; i++) {
            const float *x = i & 1 ? s->v + 12 : s->v, *y = i & 2 ? s->v + 12 : s->v, *b = s->v + 12;
            q[i].uv[0] = x[0]; q[i].uv[1] = y[1]; q[i].uv[2] = b[2];
            q[i].p[0] = x[8]; q[i].p[1] = y[9]; q[i].p[2] = b[10];
            for (int j = 0; j < 4; j++) q[i].c[j] = (uint8_t)(int32_t)b[4 + j];
        }
        zd_be_draw(&e, q, idx);
    }
}
void zd_be_draw(const ZdDraw *d, const void *verts, const uint16_t *idx)
{
    static ZdOut o[65536];
    if (!gsr_draw) return;
    GsrState g = {d->prim, d->tex0, d->clamp, d->tex1, d->alpha, d->test, d->frame, d->zbuf, d->scissor, d->xyoffset, d->texa, d->fogcol, d->colclamp, d->pabe, d->fba};
    if (zd_check && (d->prim & 0x10)) check_texture(d->tex0, zd_tex_rect(d, verts));
    int lo, hi, amax = 128, psm = d->tex0 >> 20 & 63;
    zd_alphas(d, verts, &lo, &hi);
    if (hi && (d->prim & 0x10) && (d->tex0 >> 34 & 1)) {
        uint32_t c[256], n = psm >= 0x13 ? zd_palette(d->tex0, c) : 0;
        if (n) amax = 0; else amax = 255;
        for (uint32_t i = 0; i < n; i++) if ((int)(c[i] >> 24) > amax) amax = (int)(c[i] >> 24);
    }
    if (zd_unseen(d, hi, amax)) { unseen++; return; }
    if (uploads_seen != zd_uploads) { uploads_seen = zd_uploads; zd_settle(); gsr_new_clut(); }
    for (uint32_t i = 0; i < d->nverts; i++) zd_vertex(d, verts, i, &o[i]);
    if (d->kind == ZD_SCREEN) { const ZdOut *p[3] = {&o[0], &o[1], &o[2]}; emit(&g, p, (int)d->nidx); return; }
    if (d->lines) {
        g.prim = (g.prim & ~7u) | 1;
        for (uint32_t i = 0; i + 1 < d->nidx; i += 2) {
            const ZdOut *t[2] = {&o[idx[i]], &o[idx[i + 1]]};
            ZdOut cut[2];
            int seen = 1;
            if (d->kind != ZD_FLAT) for (int p = 4; p >= 0 && seen; p--) {      /* what is behind the eye is cut off */
                float da = dist(t[0], d, p), db = dist(t[1], d, p);
                if (da < 0 && db < 0) seen = 0;
                else if (da < 0 || db < 0) {
                    ZdOut r;
                    mix(&r, t[0], t[1], da / (da - db));
                    cut[da >= 0] = r; t[da >= 0] = &cut[da >= 0];
                }
            }
            if (seen && t[0]->clip[3] > 0 && t[1]->clip[3] > 0) emit(&g, t, 2);
        }
        return;
    }
    g.prim = (g.prim & ~7u) | 3;
    for (uint32_t i = 0; i + 2 < d->nidx; i += 3) {
        const ZdOut *t[3] = {&o[idx[i]], &o[idx[i + 1]], &o[idx[i + 2]]};
        if (d->cull) {                                   /* seen from the eye (constant 7), in the model's space */
            const ZdVertI *a = (const ZdVertI *)verts + idx[i], *b = (const ZdVertI *)verts + idx[i + 1], *c = (const ZdVertI *)verts + idx[i + 2];
            float e[3], f[3], v[3], s = d->fixed4 ? 1 / 16.f : 1;
            for (int k = 0; k < 3; k++) { e[k] = (float)(b->p[k] - c->p[k]) * s; f[k] = (float)(a->p[k] - b->p[k]) * s; v[k] = c->p[k] * s - d->k->m[7][k]; }
            float n = (e[1] * f[2] - e[2] * f[1]) * v[0] + (e[2] * f[0] - e[0] * f[2]) * v[1] + (e[0] * f[1] - e[1] * f[0]) * v[2];
            if (n < 0) continue;
        }
        int out = 0;
        if (d->kind != ZD_FLAT) for (int k = 0; k < 3; k++) for (int p = 0; p < 5; p++) out |= (dist(t[k], d, p) < 0) << p;
        else if (t[0]->clip[3] <= 0 || t[1]->clip[3] <= 0 || t[2]->clip[3] <= 0) continue;
        if (!out) { emit(&g, t, 3); continue; }
        ZdOut poly[2][12];
        int n = 3, w = 0;
        for (int k = 0; k < 3; k++) poly[0][k] = *t[k];
        for (int p = 4; p >= 0 && n; p--) if (out >> p & 1) {
            int m = 0;
            for (int k = 0; k < n; k++) {
                const ZdOut *a = &poly[w][k], *b = &poly[w][(k + 1) % n];
                float da = dist(a, d, p), db = dist(b, d, p);
                if (da >= 0) poly[!w][m++] = *a;
                if ((da >= 0) != (db >= 0)) mix(&poly[!w][m++], a, b, da / (da - db));
            }
            n = m; w = !w;
        }
        for (int k = 2; k < n; k++) { const ZdOut *q[3] = {&poly[w][0], &poly[w][k - 1], &poly[w][k]}; emit(&g, q, 3); }
    }
}
