/* zoe_parts.c - the walk over an object's parts: which are in view?
 *
 * An object is a tree of parts, 192 bytes each, one behind the other. For every part the original puts the matrix in use on a stack,
 * loads or multiplies the part's own, and multiplies out all eight corners of the box round it. The city outside is one object of
 * 1961 parts; 911 have nothing to draw and 905 are out of view. Here the matrix in use is a pointer, nothing is put on a stack, and a
 * part that is clearly out of view is done with. Every other one (about 145) goes through the original.
 *
 * What the original leaves in a part stays the same bit by bit: whether it is in view (+162), its depth (+156), whether it is far
 * (+188). So everything with a w is rounded as the VU0 and the FPU do; x, y and z only say on which side of the picture a corner is,
 * and a part whose corners are not beyond an edge by more than the possible error is left to the original. */
#include <math.h>
#include "hle.h"
#include "r5900_rt.h"

void GUEST_FN(zoeParts)(R5900Ctx *c);

enum { OWN = 0, WORLD = 64, CHILD = 148, NEXT = 152, DEPTH = 156, FLAGS = 160, RESULT = 162, SHAPE = 164, FAR = 188 };
enum { HIDDEN = 2, FAR_TOO = 0x10, HAS_WORLD = 0x80, NOT_NEAR = 0x2000 };
enum { BOX = 64, STRIPS = 96 };                          /* of a shape: two corners; is there anything to draw? */

static inline uint8_t *at(uint32_t a) { return a >> 28 == 7 ? hle_spr + (a & 0x3FFF) : hle_ram + (a & (HLE_RAM_SIZE - 1)); }
static inline uint32_t w(const uint8_t *p, int o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
static inline uint16_t h(const uint8_t *p, int o) { uint16_t v; memcpy(&v, p + o, 2); return v; }
static inline float f(const uint8_t *p, int o) { float v; memcpy(&v, p + o, 4); return v; }
static inline void pw(uint8_t *p, int o, uint32_t v) { memcpy(p + o, &v, 4); }

#if defined(__arm__) && defined(__ARM_NEON)
#include <arm_neon.h>
/* out[k] = m[0] * v[k].x + m[1] * v[k].y + m[2] * v[k].z + m[3] * v[k].w. In VFP: NEON cannot round toward zero */
#define COL2(op, m0, m1, m2, m3, a, b) \
    op " s20, " m0 ", " a "\n" op " s21, " m1 ", " a "\n" op " s22, " m2 ", " a "\n" op " s23, " m3 ", " a "\n" \
    op " s28, " m0 ", " b "\n" op " s29, " m1 ", " b "\n" op " s30, " m2 ", " b "\n" op " s31, " m3 ", " b "\n"
#define PAIR \
    "vldmia %[v]!, {s16-s19}\n" "vldmia %[v]!, {s24-s27}\n" \
    COL2("vmul.f32", "s0", "s1", "s2", "s3", "s16", "s24") COL2("vmla.f32", "s4", "s5", "s6", "s7", "s17", "s25") \
    COL2("vmla.f32", "s8", "s9", "s10", "s11", "s18", "s26") COL2("vmla.f32", "s12", "s13", "s14", "s15", "s19", "s27") \
    "vstmia %[o]!, {s20-s23}\n" "vstmia %[o]!, {s28-s31}\n"
static inline void product(float (*out)[4], const void *m, const void *v)
{
    __asm__ volatile("vldmia %[m], {s0-s15}\n" PAIR PAIR : [o] "+r"(out), [v] "+r"(v) : [m] "r"(m)
        : "memory", "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15");
}
static inline int all_finite(const void *p, int n)           /* n times four numbers, none with exponent 255 */
{
    uint32x4_t m = vdupq_n_u32(0);
    for (int i = 0; i < n; i++) m = vmaxq_u32(m, vshlq_n_u32(vld1q_u32((const uint32_t *)p + 4 * i), 1));
    uint32x2_t a = vpmax_u32(vget_low_u32(m), vget_high_u32(m));
    return vget_lane_u32(vpmax_u32(a, a), 0) < 0xFF000000u;
}
/* are all eight corners clearly beyond the same side? For each: the least of (x, y, z) - |w| and of -(x, y, z) - |w| */
static inline int beyond(const float (*m)[4], const float *a, const float *b)
{
    float32x4_t m0 = vld1q_f32(m[0]), m1 = vld1q_f32(m[1]), m2 = vld1q_f32(m[2]), m3 = vld1q_f32(m[3]);
    float32x4_t x[2] = {vmlaq_n_f32(m3, m0, a[0]), vmlaq_n_f32(m3, m0, b[0])}, y[2] = {vmulq_n_f32(m1, a[1]), vmulq_n_f32(m1, b[1])}, z[2] = {vmulq_n_f32(m2, a[2]), vmulq_n_f32(m2, b[2])};
    float32x4_t over = vdupq_n_f32(1e30f), under = over;
#pragma GCC unroll 8
    for (int k = 0; k < 8; k++) {
        float32x4_t p = vaddq_f32(vaddq_f32(x[k & 1], y[k >> 1 & 1]), z[k >> 2]), d = vdupq_lane_f32(vget_high_f32(vabsq_f32(p)), 1);
        over = vminq_f32(over, vsubq_f32(p, d)); under = vminq_f32(under, vsubq_f32(vnegq_f32(p), d));
    }
    /* no sum is larger than this; eight roundings of 2^-24 each */
    float32x4_t most = vaddq_f32(vabsq_f32(m3), vmaxq_f32(vabsq_f32(vsubq_f32(x[0], m3)), vabsq_f32(vsubq_f32(x[1], m3))));
    most = vaddq_f32(vaddq_f32(most, vmaxq_f32(vabsq_f32(y[0]), vabsq_f32(y[1]))), vmaxq_f32(vabsq_f32(z[0]), vabsq_f32(z[1])));
    most = vmulq_n_f32(vaddq_f32(most, vdupq_lane_f32(vget_high_f32(most), 1)), 1 / 524288.f);
    uint32x4_t is = vsetq_lane_u32(0, vorrq_u32(vcgtq_f32(over, most), vcgtq_f32(under, most)), 3);
    uint32x2_t r = vorr_u32(vget_low_u32(is), vget_high_u32(is));
    return (vget_lane_u32(r, 0) | vget_lane_u32(r, 1)) != 0;
}
#else
static void product(float (*out)[4], const void *mm, const void *vv)
{
    float m[4][4], v[4][4];
    memcpy(m, mm, 64); memcpy(v, vv, 64);
    for (int k = 0; k < 4; k++) for (int i = 0; i < 4; i++) {
        float s = m[0][i] * v[k][0];
        s = s + m[1][i] * v[k][1]; s = s + m[2][i] * v[k][2]; s = s + m[3][i] * v[k][3];
        out[k][i] = s;
    }
}
static int all_finite(const void *p, int n)
{
    for (int i = 0; i < 4 * n; i++) if (w(p, 4 * i) << 1 >= 0xFF000000u) return 0;
    return 1;
}
static int beyond(const float (*m)[4], const float *a, const float *b)
{
    float over[3] = {1e30f, 1e30f, 1e30f}, under[3] = {1e30f, 1e30f, 1e30f}, most[4];
    for (int i = 0; i < 4; i++) {
        most[i] = fabsf(m[3][i]);
        for (int j = 0; j < 3; j++) { float u = fabsf(m[j][i] * a[j]), v = fabsf(m[j][i] * b[j]); most[i] += u > v ? u : v; }
    }
    for (int k = 0; k < 8; k++) {
        float p[4];
        for (int i = 0; i < 4; i++) p[i] = m[3][i] + m[0][i] * (k & 1 ? b : a)[0] + m[1][i] * (k & 2 ? b : a)[1] + m[2][i] * (k & 4 ? b : a)[2];
        for (int i = 0; i < 3; i++) { over[i] = fminf(over[i], p[i] - fabsf(p[3])); under[i] = fminf(under[i], -p[i] - fabsf(p[3])); }
    }
    for (int i = 0; i < 3; i++) { float e = (most[i] + most[3]) / 524288.f; if (over[i] > e || under[i] > e) return 1; }
    return 0;
}
#endif

static inline float not_below_0(float x) { return x > 0 ? x : 0; }

static struct { uint32_t view[16]; float scale, base; uint32_t far; int fine; } V;     /* the same for the whole walk */

static int out_of_view(uint8_t *n, const uint8_t *world, const uint8_t *shape)     /* 1: it is, and all is noted; 0: ask the original */
{
    float m[4][4], a[3], b[3];
    memcpy(a, shape + BOX, 12); memcpy(b, shape + BOX + 12, 12);
    if (!V.fine || !all_finite(world, 4) || !all_finite(shape + BOX, 1) || !all_finite(shape + BOX + 8, 1)) return 0;
    product(m, V.view, world);
    if (!all_finite(m, 4)) return 0;
    /* w of the corners, in the order of the original's sums */
    const float x0 = m[0][3] * a[0], x1 = m[0][3] * b[0], y0 = m[1][3] * a[1], y1 = m[1][3] * b[1], z0 = m[2][3] * a[2], z1 = m[2][3] * b[2], t = m[3][3];
    const float s0 = x0 + y0, s1 = x1 + y0, s2 = x0 + y1, s3 = x1 + y1;
    const float first = (s0 + z0) + t, fifth = (s3 + z1) + t;
    float least = 1e20f, c[8] = {first, (s1 + z0) + t, (s2 + z0) + t, (s3 + z0) + t, fifth, (s2 + z1) + t, (s1 + z1) + t, (s0 + z1) + t};
    for (int k = 0; k < 8; k++) if (c[k] < least) least = c[k];
    float d = not_below_0(first * V.scale + V.base) + not_below_0(fifth * V.scale + V.base), near = not_below_0(least * V.scale + V.base);
    if (!(d < 1e30f) || !(near < 1e30f)) return 0;
    uint32_t flags = h(n, FLAGS);
    int far = V.far < fpu_cvt_w(f2u(near));
    if (far ? (flags & (NOT_NEAR | FAR_TOO)) != 0 : !(flags & NOT_NEAR)) if (!beyond((const float (*)[4])m, a, b)) return 0;
    pw(n, DEPTH, fpu_cvt_w(f2u(d)));
    n[FAR] = (uint8_t)far;
    n[RESULT] = 2; n[RESULT + 1] = 0;
    return 1;
}

static void original(R5900Ctx *c, uint32_t a, uint8_t *n, const uint8_t *now)      /* for this part alone */
{
    uint32_t next = w(n, NEXT), child = w(n, CHILD);
    pw(n, NEXT, 0); pw(n, CHILD, 0);
    memcpy(&c->vu0.vf[28], now, 64);
    c->r[4].d[0] = SX32(a);
    GUEST_FN(zoeParts)(c);
    pw(n, NEXT, next); pw(n, CHILD, child);
}

/* Going from part to part waits for the memory each time: where the next one is stands in this one. The city's tree is the same every frame,
 * and all its parts have their matrix, so the order of the last walk is kept. It is only a guess: every link is looked at again, many at
 * once, before it is used. A second large object may be walked in the same frame, so a few trees are kept. A new one is written down in the
 * spare place, which only becomes a kept one if the tree is worth it: one that is not leaves the others alone. */
enum { DEEP = 8192, KEEP = 4096, WORTH = 64, TREES = 4 };
static struct Seen { uint32_t part, next, child, shape; } trees[TREES][KEEP], *seen = trees[0];      /* seen: the one in use */
static struct { uint32_t first, n, used; } tree[TREES];  /* n 0: nothing kept */
static uint32_t nseen, spare, walks;
static int plain;                                        /* so far every part of this walk had its matrix and was not hidden */
static uint16_t full[KEEP];
static int again(R5900Ctx *c, uint32_t first, const uint8_t *now)
{
    uint32_t t = 0, n = 0, bad = 0;
    while (t < TREES && !(tree[t].n && tree[t].first == first)) t++;
    if (t == TREES) return 0;
    seen = trees[t]; nseen = tree[t].n; tree[t].used = walks;
    for (uint32_t i = 0; i < nseen; i++) {
        const struct Seen *s = &seen[i];
        if (i + 8 < nseen) { const uint8_t *p = at(s[8].part); __builtin_prefetch(p + CHILD); __builtin_prefetch(p + FLAGS); __builtin_prefetch(at(s[8].shape) + STRIPS); __builtin_prefetch(s + 12); }
        const uint8_t *p = at(s->part);
        bad |= (w(p, NEXT) ^ s->next) | (w(p, CHILD) ^ s->child) | (w(p, SHAPE) ^ s->shape) | ((h(p, FLAGS) & (HIDDEN | HAS_WORLD)) ^ HAS_WORLD);
        full[n] = (uint16_t)i;
        n += h(at(s->shape), STRIPS) != 0;
    }
    if (bad) { tree[t].n = 0; return 0; }
    for (uint32_t i = 0; i < n; i++) {
        if (i + 4 < n) { const struct Seen *s = &seen[full[i + 4]]; const uint8_t *p = at(s->part); __builtin_prefetch(p + WORLD); __builtin_prefetch(p + WORLD + 32); __builtin_prefetch(at(s->shape) + BOX); }
        const struct Seen *s = &seen[full[i]];
        uint8_t *p = at(s->part);
        if (!out_of_view(p, p + WORLD, at(s->shape))) original(c, s->part, p, now);
    }
    return 1;
}

static uint32_t line[DEEP];                              /* the parts still to do, of all levels */
static void walk(R5900Ctx *c, uint32_t first, const uint8_t *now, uint32_t to)     /* now: the matrix in use; line is free from `to` on */
{
    uint32_t k = to;
    for (uint32_t n = first; n; n = w(at(n), NEXT)) {    /* the last one comes first */
        if (k == DEEP) rt_fatal(c, "zoe_parts: too many parts", first, k);
        line[k++] = n;
    }
    while (k > to) {
        uint32_t a = line[--k];
        uint8_t *n = at(a);
        if (k >= to + 3) {                               /* the Vita fetches nothing ahead by itself */
            const uint8_t *p = at(line[k - 3]), *q = at(w(at(line[k - 2]), SHAPE));
            __builtin_prefetch(p + WORLD); __builtin_prefetch(p + WORLD + 32); __builtin_prefetch(p + FLAGS);
            __builtin_prefetch(q + BOX); __builtin_prefetch(q + STRIPS);
        }
        uint32_t flags = h(n, FLAGS), child = w(n, CHILD);
        if ((flags & (HIDDEN | HAS_WORLD)) != HAS_WORLD || nseen == KEEP) plain = 0;
        if (plain) seen[nseen++] = (struct Seen){a, w(n, NEXT), child, w(n, SHAPE)};
        if (flags & HIDDEN) continue;
        const uint8_t *shape = at(w(n, SHAPE));
        int empty = !h(shape, STRIPS), whole = 1;
        if (!(flags & HAS_WORLD)) {
            float m[4][4];
            whole = all_finite(now, 4) && all_finite(n + OWN, 4);
            if (whole) { product(m, now, n + OWN); memcpy(n + WORLD, m, 64); }
        }
        if (!whole || (!empty && !out_of_view(n, n + WORLD, shape))) original(c, a, n, now);
        if (child) walk(c, child, n + WORLD, k);
    }
}

HLE_FN(zoeParts)
{
    uint32_t now[16];
    const uint8_t *k = hle_spr + 0x100;
    memcpy(now, &c->vu0.vf[28], 64);
    memcpy(V.view, &c->vu0.vf[20], 64);
    V.scale = f(k, 0); V.base = f(k, 4); V.far = w(hle_spr, 0x134) >> 1;
    V.fine = all_finite(V.view, 4) && all_finite(k, 1);
    uint32_t first = (uint32_t)c->r[4].d[0];
    walks++;
    if (!again(c, first, (const uint8_t *)now)) {
        seen = trees[spare]; nseen = 0; plain = 1;
        walk(c, first, (const uint8_t *)now, 0);
        if (plain && nseen >= WORTH) {
            tree[spare].first = first; tree[spare].n = nseen; tree[spare].used = walks;
            for (uint32_t t = 0; t < TREES; t++) if (!tree[t].n) { spare = t; break; } else if (tree[t].used < tree[spare].used) spare = t;
            tree[spare].n = 0;
        }
    }
    memcpy(&c->vu0.vf[28], now, 64);
}
