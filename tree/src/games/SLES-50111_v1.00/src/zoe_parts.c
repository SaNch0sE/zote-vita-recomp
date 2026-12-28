/* zoe_parts.c - the walk over an object's parts: which are in view?
 *
 * An object is a tree of parts, 192 bytes each, one behind the other. For every part the original puts the matrix in use on a stack,
 * loads or multiplies the part's own, and multiplies out all eight corners of the box round it. The city outside is one object of
 * 1961 parts; 911 have nothing to draw and 905 are out of view. Here the matrix in use is a pointer, nothing is put on a stack, and a
 * part that is clearly out of view is done with. Every other one (about 145) goes through the original.
 *
 * What the original leaves in a part stays the same bit by bit: whether it is in view (+162), its depth (+156), whether it is far
 * (+188). So everything with a w is rounded as the VU0 and the FPU do; x, y and z only say on which side of the picture a corner is,
 * and a part whose corners are not beyond an edge by more than the possible error is left to the original.
 *
 * No corner is multiplied out. All corners are beyond an edge if the least of x - |w| is above 0; -|w| is the lesser of w and -w, so that is the
 * lesser of two sums, each without a bend, and over a box the least of such a sum is the least of each axis added up. The same for the least w:
 * rounding toward zero never turns an order round, so the least of the eight sums is, to the bit, the sum of the least terms.
 *
 * Of the city's 954 matrices only 29 differ in more than the place. What depends on the first three rows is worked out once for each such kind. */
#include <math.h>
#include <stdlib.h>
#include "hle.h"
#include "r5900_rt.h"
#include "zoe_mat.h"
#include "zoe.h"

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
typedef float32x4_t V4;
#define LD(p) vld1q_f32(p)
#define ST(p, v) vst1q_f32(p, v)
#define MLA(to, v, by, lane) vmlaq_lane_f32(to, v, (lane) < 2 ? vget_low_f32(by) : vget_high_f32(by), (lane) & 1)
#define MUL(v, by, lane) vmulq_lane_f32(v, (lane) < 2 ? vget_low_f32(by) : vget_high_f32(by), (lane) & 1)
#define ALL(v, lane) vdupq_lane_f32((lane) < 2 ? vget_low_f32(v) : vget_high_f32(v), (lane) & 1)
#define ADD(a, b) vaddq_f32(a, b)
#define SUB(a, b) vsubq_f32(a, b)
#define ABS(a) vabsq_f32(a)
#define MAX(a, b) vmaxq_f32(a, b)
#define TIMES(a, x) vmulq_n_f32(a, x)
#define LAST3(p) vextq_f32(vld1q_f32((p) + 2), vld1q_f32((p) + 2), 1)          /* p[3..5], and one more */
#else
typedef struct { float f[4]; } V4;
#define EACH(e) ({ V4 r_; for (int i = 0; i < 4; i++) r_.f[i] = (e); r_; })
static inline void ST(float *p, V4 v) { memcpy(p, &v, 16); }
static inline V4 LD(const float *p) { V4 r; memcpy(&r, p, 16); return r; }
static inline V4 MLA(V4 to, V4 v, V4 by, int lane) { return EACH(to.f[i] + v.f[i] * by.f[lane]); }
static inline V4 MUL(V4 v, V4 by, int lane) { return EACH(v.f[i] * by.f[lane]); }
static inline V4 ALL(V4 v, int lane) { return EACH(v.f[lane]); }
static inline V4 ADD(V4 a, V4 b) { return EACH(a.f[i] + b.f[i]); }
static inline V4 SUB(V4 a, V4 b) { return EACH(a.f[i] - b.f[i]); }
static inline V4 ABS(V4 a) { return EACH(fabsf(a.f[i])); }
static inline V4 MAX(V4 a, V4 b) { return EACH(fmaxf(a.f[i], b.f[i])); }
static inline V4 TIMES(V4 a, float x) { return EACH(a.f[i] * x); }
static inline V4 LAST3(const float *p) { V4 r = {{p[3], p[4], p[5], p[3]}}; return r; }
#endif

static struct {                                          /* the same for the whole walk */
    V4 v[4], size[4];                                    /* the view's columns; without sign, w added, and as an error */
    float w[4], scale, base, most, zero;                 /* in this order: exact() */
    uint32_t far; int fine;
} V;

/* what parts whose matrix differs only in the place have in common */
typedef struct {
    V4 p[3], pa[3], q[3], qa[3], err;                    /* each axis in view: x, y, z + w and - w; their sizes; what may be wrong for 1 of length */
    float row[12], w[3];
} Kind;
static void unused(Kind *k) { memset(k->row, 0xFF, sizeof k->row); memset(&k->err, 0xFF, sizeof k->err); }     /* not numbers: no part has it, and none would pass */
static void kind_of(Kind *k, const float *world)
{
    memcpy(k->row, world, 48);
    for (int j = 0; j < 3; j++) {
        const V4 c = LD(world + 4 * j), s = ABS(c);
        const V4 m = MLA(MLA(MLA(MUL(V.v[0], c, 0), V.v[1], c, 1), V.v[2], c, 2), V.v[3], c, 3), e = MLA(MLA(MLA(MUL(V.size[0], s, 0), V.size[1], s, 1), V.size[2], s, 2), V.size[3], s, 3);
        k->p[j] = ADD(m, ALL(m, 3)); k->q[j] = SUB(m, ALL(m, 3)); k->pa[j] = ABS(k->p[j]); k->qa[j] = ABS(k->q[j]);
        k->err = j ? MAX(k->err, e) : e;
        float t = V.w[0] * world[4 * j];                 /* to the bit, in the order of the original's sum */
        t = t + V.w[1] * world[4 * j + 1]; t = t + V.w[2] * world[4 * j + 2]; k->w[j] = t + V.w[3] * world[4 * j + 3];
    }
}

static inline void rows_w(float *to, const float *world)      /* Kind.w by itself */
{
    for (int j = 0; j < 3; j++) {
        float t = V.w[0] * world[4 * j];
        t = t + V.w[1] * world[4 * j + 1]; t = t + V.w[2] * world[4 * j + 2]; to[j] = t + V.w[3] * world[4 * j + 3];
    }
}
typedef struct { uint32_t depth, depth_i, near, near_i; } Exact;      /* two numbers, and as whole ones */
#if defined(__arm__) && defined(__ARM_NEON)
/* a > b. Not vcgtq_f32: as NEON takes the smallest numbers for 0, GCC makes four comparisons of the VFP of it, with the numbers taken over one by one
 * and a wait for the flags each: with them look() took 600 cycles */
static inline uint32x4_t more(V4 a, V4 b) { uint32x4_t r; __asm__("vcgt.f32 %q0, %q1, %q2" : "=w"(r) : "w"(a), "w"(b)); return r; }
/* Is it the kind (and every number one)? Then the first is not 0. Are all corners clearly beyond the same side? Then the second is 0. Clearly inside of all? Then the third is not 0 */
static inline uint32x4_t look(const Kind *k, const float *world, const float *box)
{
    const V4 a = LD(box), b = LAST3(box), t = LD(world + 12), ta = ABS(t);
    const V4 c = vmulq_n_f32(vaddq_f32(a, b), .5f), h = vabsq_f32(vmulq_n_f32(vsubq_f32(b, a), .5f)), far = vaddq_f32(vabsq_f32(c), h);
    uint32x4_t other = veorq_u32(vld1q_u32((const uint32_t *)world), vld1q_u32((const uint32_t *)k->row));
    V4 m = MUL(V.v[0], t, 0), e = MUL(V.size[0], ta, 0);
    m = MLA(m, V.v[1], t, 1); e = MLA(e, V.size[1], ta, 1);
    other = vorrq_u32(other, veorq_u32(vld1q_u32((const uint32_t *)world + 4), vld1q_u32((const uint32_t *)k->row + 4)));
    m = MLA(m, V.v[2], t, 2); e = MLA(e, V.size[2], ta, 2);
    other = vorrq_u32(other, veorq_u32(vld1q_u32((const uint32_t *)world + 8), vld1q_u32((const uint32_t *)k->row + 8)));
    m = MLA(m, V.v[3], t, 3); e = MLA(e, V.size[3], ta, 3);
    const V4 err = k->err;
    e = MLA(e, err, far, 0);
    V4 p = ADD(m, ALL(m, 3)), q = SUB(m, ALL(m, 3));
    e = MLA(e, err, far, 1);
    p = MLA(p, k->p[0], c, 0); q = MLA(q, k->q[0], c, 0);
    e = MLA(e, err, far, 2);
    V4 ps = MUL(k->pa[0], h, 0), qs = MUL(k->qa[0], h, 0);
    p = MLA(p, k->p[1], c, 1); q = MLA(q, k->q[1], c, 1); ps = MLA(ps, k->pa[1], h, 1); qs = MLA(qs, k->qa[1], h, 1);
    p = MLA(p, k->p[2], c, 2); q = MLA(q, k->q[2], c, 2); ps = MLA(ps, k->pa[2], h, 2); qs = MLA(qs, k->qa[2], h, 2);
    ps = ADD(ps, e); qs = ADD(qs, e);
    const uint32x4_t p_over = more(p, ps), q_under = more(vnegq_f32(q), qs), inside = vandq_u32(p_over, q_under);
    const uint32x4_t over = vandq_u32(p_over, more(q, qs)), under = vandq_u32(more(vnegq_f32(p), ps), q_under);
    const uint32x4_t fine = vandq_u32(vceqq_u32(other, vdupq_n_u32(0)), more(vdupq_n_f32(1e30f), e)), in = vmvnq_u32(vorrq_u32(over, under));
    const uint32x2_t w = vcreate_u32(0xFFFFFFFF00000000ull), third = vand_u32(vget_low_u32(inside), vorr_u32(vget_high_u32(inside), w));
    return vcombine_u32(vpmin_u32(vand_u32(vget_low_u32(fine), vget_high_u32(fine)), vand_u32(vget_low_u32(in), vorr_u32(vget_high_u32(in), w))), vpmin_u32(third, third));
}
typedef uint32x4_t Look;
static inline uint32_t is_kind(Look r) { return vgetq_lane_u32(r, 0); }
static inline uint32_t in_view(Look r) { return vgetq_lane_u32(r, 1); }
static inline uint32_t all_in(Look r) { return vgetq_lane_u32(r, 2); }
/* w of the first, the fifth and the least corner, each sum in the order of the original's. min and max are NEON's: they round nothing, and the
 * comparisons of VFP wait for the flags each time */
static inline Exact exact(const float *kw, const float *world, const float *box)
{
    Exact r;
    __asm__("vldmia %[b], {s0-s5}\n" "vldmia %[k], {s6-s8}\n" "vldmia %[t], {s12-s15}\n" "vldmia %[v], {s24-s31}\n"
        "vmul.f32 s9, s24, s12\n" "vmul.f32 s16, s6, s0\n" "vmul.f32 s17, s7, s1\n" "vmul.f32 s18, s8, s2\n"
        "vmul.f32 s20, s6, s3\n" "vmul.f32 s21, s7, s4\n" "vmul.f32 s22, s8, s5\n" "vmla.f32 s9, s25, s13\n"
        "vadd.f32 s0, s16, s17\n" "vadd.f32 s1, s20, s21\n" "vmla.f32 s9, s26, s14\n" "vmin.f32 d10, d8, d10\n" "vmin.f32 d8, d9, d11\n"
        "vadd.f32 s0, s0, s18\n" "vadd.f32 s1, s1, s22\n" "vmla.f32 s9, s27, s15\n" "vadd.f32 s2, s20, s21\n" "vadd.f32 s2, s2, s16\n"
        "vadd.f32 s0, s0, s9\n" "vadd.f32 s1, s1, s9\n" "vadd.f32 s2, s2, s9\n" "vmin.f32 d1, d1, d15\n"
        "vmov.f32 s12, s29\n" "vmov.f32 s13, s29\n" "vmov.f32 s14, s29\n" "vmov.i32 d8, #0\n"
        "vmla.f32 s12, s0, s28\n" "vmla.f32 s13, s1, s28\n" "vmla.f32 s14, s2, s28\n"
        "vmax.f32 d6, d6, d8\n" "vmax.f32 d7, d7, d8\n" "vadd.f32 s12, s12, s13\n" "vcvt.s32.f32 s15, s14\n" "vcvt.s32.f32 s13, s12\n"
        "vmov %[d], %[di], d6\n" "vmov %[n], %[ni], d7\n"
        : [d] "=r"(r.depth), [di] "=r"(r.depth_i), [n] "=r"(r.near), [ni] "=r"(r.near_i) : [b] "r"(box), [k] "r"(kw), [t] "r"(world + 12), [v] "r"(V.w), "m"(*(const float (*)[6])box), "m"(*(const float (*)[3])kw), "m"(*(const float (*)[4])(world + 12)), "m"(V)
        : "d0", "d1", "d2", "d3", "d4", "d6", "d7", "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15");
    return r;
}
#else
typedef struct { uint32_t r[3]; } Look;
static Look look(const Kind *k, const float *world, const float *box)
{
    Look r = {{0, 1, 1}};
    const V4 a = LD(box), b = LAST3(box), t = LD(world + 12), ta = ABS(t);
    const V4 c = TIMES(ADD(a, b), .5f), h = ABS(TIMES(SUB(b, a), .5f)), far = ADD(ABS(c), h);
    const V4 m = MLA(MLA(MLA(MUL(V.v[0], t, 0), V.v[1], t, 1), V.v[2], t, 2), V.v[3], t, 3);
    V4 e = MLA(MLA(MLA(MUL(V.size[0], ta, 0), V.size[1], ta, 1), V.size[2], ta, 2), V.size[3], ta, 3), p = ADD(m, ALL(m, 3)), q = SUB(m, ALL(m, 3)), ps = e, qs;
    for (int j = 0; j < 3; j++) e = MLA(e, k->err, far, j);
    ps = qs = e;
    for (int j = 0; j < 3; j++) { p = MLA(p, k->p[j], c, j); q = MLA(q, k->q[j], c, j); ps = MLA(ps, k->pa[j], h, j); qs = MLA(qs, k->qa[j], h, j); }
    r.r[0] = !memcmp(world, k->row, 48) && e.f[0] < 1e30f && e.f[1] < 1e30f && e.f[2] < 1e30f && e.f[3] < 1e30f;
    for (int i = 0; i < 3; i++) if ((p.f[i] > ps.f[i] && q.f[i] > qs.f[i]) || (-p.f[i] > ps.f[i] && -q.f[i] > qs.f[i])) r.r[1] = 0;
    for (int i = 0; i < 3; i++) if (!(p.f[i] > ps.f[i] && -q.f[i] > qs.f[i])) r.r[2] = 0;
    return r;
}
static uint32_t is_kind(Look r) { return r.r[0]; }
static uint32_t in_view(Look r) { return r.r[1]; }
static uint32_t all_in(Look r) { return r.r[2]; }
static Exact exact(const float *kw, const float *world, const float *a)
{
    float t = V.w[0] * world[12];
    t = t + V.w[1] * world[13]; t = t + V.w[2] * world[14]; t = t + V.w[3] * world[15];
    const float x0 = kw[0] * a[0], x1 = kw[0] * a[3], y0 = kw[1] * a[1], y1 = kw[1] * a[4], z0 = kw[2] * a[2], z1 = kw[2] * a[5];
    const float first = ((x0 + y0) + z0) + t, fifth = ((x1 + y1) + z1) + t;
    float least = (((x0 < x1 ? x0 : x1) + (y0 < y1 ? y0 : y1)) + (z0 < z1 ? z0 : z1)) + t;
    if (least > V.most) least = V.most;
#define NOT_BELOW_0(e) ({ float x_ = (e); x_ > 0 ? x_ : 0; })
    const float d = NOT_BELOW_0(first * V.scale + V.base) + NOT_BELOW_0(fifth * V.scale + V.base), near = NOT_BELOW_0(least * V.scale + V.base);
    return (Exact){f2u(d), fpu_cvt_w(f2u(d)), f2u(near), fpu_cvt_w(f2u(near))};
}
#endif

static inline int same_rows(const float *a, const float *b)
{
#if defined(__arm__) && defined(__ARM_NEON)
    const uint32_t *p = (const uint32_t *)(const void *)a, *q = (const uint32_t *)(const void *)b;
    uint32_t bad = 0;
    for (int i = 0; i < 12; i += 4) bad |= (p[i] ^ q[i]) | (p[i + 1] ^ q[i + 1]) | (p[i + 2] ^ q[i + 2]) | (p[i + 3] ^ q[i + 3]);
    return !bad;
#else
    return !memcmp(a, b, 48);
#endif
}
#define OPEN 0x004DBB08u                                 /* parts so far in this packet: 0, 1, more */
typedef struct { uint32_t depth; uint8_t far, result, how, light; uint32_t more; } Found;      /* of one part; more: its place in Exec.kept */
static void note(uint8_t *n, const Found *r) { pw(n, DEPTH, r->depth); n[FAR] = r->far; n[RESULT] = r->result; n[RESULT + 1] = 0; }
static int out_of_view(const uint8_t *n, const float *world, const uint8_t *shape, Kind *k, int loose, Found *to)     /* 1: it is; 2: all of it is in view, judge() has the rest to do; 0: judge() has to find out */
{
    const float *box = (const float *)(shape + BOX);
    if (!same_rows(k->row, world)) {
        if (loose && gw(OPEN)) return 0;                 /* its own turn, as each falling piece has: judge() finds out at once */
        if (!V.fine || !all_finite(world, 3)) return 0;
        kind_of(k, world);
    }
    const Look r = look(k, world, box);
    if (!is_kind(r)) return 0;
    const Exact x = exact(k->w, world, box);
    if (x.depth >= 0x7149F2CAu || x.near >= 0x7149F2CAu) return 0;      /* 1e30; neither is below 0 */
    uint32_t flags = h(n, FLAGS);
    int far = V.far < x.near_i;
    if (far ? (flags & (NOT_NEAR | FAR_TOO)) != 0 : !(flags & NOT_NEAR)) if (in_view(r)) {
        if (!all_in(r)) return 0;
        to->depth = x.depth_i; to->far = (uint8_t)far; to->result = 0;
        return 2;
    }
    to->depth = x.depth_i; to->far = (uint8_t)far; to->result = 2;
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

/* A part that may be in view, all of it: the exact test, its light, its head in the drawing packet. The original does this with some fifteen small
 * functions, a stack and a check of every address, about 17,000 cycles a part; when a building comes down 660 parts a frame are drawn.
 * 0: ask the original (the first part of an object also opens the packet). n + WORLD holds its matrix */
enum { MIDDLE = 128, ALTERED = 168, SLOT = 172, TURNED = 184 };
enum { LATER = 1, NO_LIGHT = 0x40 };
#define PACKET 0x004DBB10u                               /* what is being written, in the scratchpad */
#define CAMERA 0x004DBB14u
#define LIGHTS 0x004A79C4u                               /* a list */
#define LIGHT_NOW 0x004A7AA8u                            /* four places, the first is used */
#define PROGRAMS 0x004A7920u                             /* VU1 programs: by light, then clipped or not */
#define QUEUES 0x004A946Cu
int zoe_vu0(R5900Ctx *c, uint32_t addr);                 /* one routine of the VU0 program */
void HLE_CALL(zoeSprFlush)(R5900Ctx *c);

/* The lights that are on, in the list's order, four side by side: written down before a walk. A number of NEON's may be off by a few of the last places: what is
 * that close to the edge of a light's reach is asked of light_of() below */
enum { LAMPS = 64 };
struct Lamp4 { float x[4], y[4], z[4], r[4]; };
static struct Lamp4 lamps[LAMPS / 4];
static uint32_t lamp_at[LAMPS], nlamps, lamps_new;                  /* more than LAMPS: too many, or one with a number that is none */
static void lamps_now(void)                              /* written only if another than before: the fourth core may be reading them. lamps_new counts how often */
{
    uint32_t n = 0, other = 0, four_at[4];
    struct Lamp4 q;
    for (uint32_t l = gw(LIGHTS); l || n & 3; ) {
        const uint32_t k = n & 3;
        if (l) {
            const uint8_t *p = at(l);
            const uint32_t me = l;
            l = w(p, 52);
            if (!(p[57] & 2)) continue;
            const float reach = f(p, 36);
            if (n >= LAMPS || !all_finite((const float *)p, 1) || !(reach >= 0 && reach < 1e15f)) { lamps_new += nlamps != LAMPS + 1; nlamps = LAMPS + 1; return; }
            q.x[k] = f(p, 0); q.y[k] = f(p, 4); q.z[k] = f(p, 8); q.r[k] = reach; four_at[k] = me;
        } else { q.x[k] = q.y[k] = q.z[k] = 1e18f; q.r[k] = 0; four_at[k] = 0; }
        if ((++n & 3) == 0) {
            const uint32_t i = n / 4 - 1;
            if (memcmp(&lamps[i], &q, sizeof q) || memcmp(&lamp_at[4 * i], four_at, 16)) { lamps[i] = q; memcpy(&lamp_at[4 * i], four_at, 16); other = 1; }
        }
    }
    while (n && !lamp_at[n - 1]) n--;
    if (other || n != nlamps) { nlamps = n; lamps_new++; }
}
static int light_reaches(R5900Ctx *c, const uint8_t *mid, int fine, const uint8_t *p)
{
    uint32_t dist;
    if (fine && all_finite((const float *)p, 1)) {
        const float x = f(mid, 0) - f(p, 0), y = f(mid, 4) - f(p, 4), z = f(mid, 8) - f(p, 8);
        const float xx = x * x, yy = y * y, zz = z * z;
        const float s = (xx + yy) + zz;
        dist = f2u(s);
    } else {
        memcpy(&c->vu0.vf[4], mid, 16); memcpy(&c->vu0.vf[5], p, 16);
        zoe_vu0(c, 0xD60);
        dist = c->vu0.vf[6].w[0];
    }
    uint32_t r = fpu_add(w(mid, 12), w(p, 36));
    r = fpu_mul(r, r);
    return F(dist) < F(r);
}
static uint32_t light_for(R5900Ctx *c, const uint8_t *n)     /* the first light that reaches it; also on core 3 */
{
    const uint8_t *mid = n + MIDDLE;
    const int fine = all_finite((const float *)mid, 1);
    uint32_t l = gw(LIGHTS), found = 0;
    const float ball = f(mid, 12);
    if (fine && nlamps <= LAMPS && ball >= 0 && ball < 1e15f && fabsf(f(mid, 0)) < 1e15f && fabsf(f(mid, 4)) < 1e15f && fabsf(f(mid, 8)) < 1e15f) {
        for (uint32_t i = 0; i * 4 < nlamps; i++) {
            uint32_t maybe, sure;                        /* a bit for each of the four */
#if defined(__arm__) && defined(__ARM_NEON)
            const V4 m = LD((const float *)(const void *)mid);
            const V4 x = SUB(ALL(m, 0), LD(lamps[i].x)), y = SUB(ALL(m, 1), LD(lamps[i].y)), z = SUB(ALL(m, 2), LD(lamps[i].z)), r = ADD(ALL(m, 3), LD(lamps[i].r));
            const V4 d = vmlaq_f32(vmlaq_f32(vmulq_f32(x, x), y, y), z, z), rr = vmulq_f32(r, r);
            const uint16x4_t a = vmovn_u32(more(TIMES(rr, 1 + 1 / 65536.f), d)), b = vmovn_u32(more(TIMES(rr, 1 - 1 / 65536.f), d)), bits = vcreate_u16(0x0008000400020001ull);
            const uint16x4_t ab = vpadd_u16(vand_u16(a, bits), vand_u16(b, bits)), sum = vpadd_u16(ab, ab);
            const uint32_t both = vget_lane_u32(vreinterpret_u32_u16(sum), 0);
            maybe = both & 15; sure = both >> 16;
#else
            maybe = sure = 0;
            for (int k = 0; k < 4; k++) {
                const float x = f(mid, 0) - lamps[i].x[k], y = f(mid, 4) - lamps[i].y[k], z = f(mid, 8) - lamps[i].z[k], r = ball + lamps[i].r[k], d = x * x + y * y + z * z, rr = r * r;
                if (rr * (1 + 1 / 65536.f) > d) maybe |= 1u << k;
                if (rr * (1 - 1 / 65536.f) > d) sure |= 1u << k;
            }
#endif
            for (; maybe; maybe &= maybe - 1) {
                const uint32_t k = (uint32_t)__builtin_ctz(maybe), q = i * 4 + k;
                if (q < nlamps && (sure >> k & 1 || light_reaches(c, mid, fine, at(lamp_at[q])))) return lamp_at[q];
            }
        }
        return 0;
    }
    for (; l; l = w(at(l), 52)) if ((at(l)[57] & 2) && light_reaches(c, mid, fine, at(l))) { found = l; break; }
    return found;
}

/* Is it smaller than so many pixels of the 960 across? By the box round it, so never too small a number. Nothing of the game asks what was drawn: its depth
 * and whether it is in view are noted before. Only where much is drawn: the pass before had MANY parts in view, these included.
 * --tiny N: the limit, 0: draw all. */
enum { MANY = 250 };
static int fast_test;                                    /* --as-drawn, a test: as if there was a picture */
static int tiny_px = 6, with_mate = 1;                   /* --mate 0: without core 3 */
static struct { unsigned pass, n, before; } drawn;
int zoe_parts_arg(int argc, char **argv, int *i)
{
    if (!strcmp(argv[*i], "--as-drawn")) { fast_test = 1; return 1; }
    if (*i + 1 < argc && !strcmp(argv[*i], "--mate")) { with_mate = atoi(argv[++*i]); return 1; }
    if (*i + 1 >= argc || strcmp(argv[*i], "--tiny")) return 0;
    tiny_px = atoi(argv[++*i]);
    return 1;
}
static void tiny_pass(void)                              /* before the first of a pass */
{
    const unsigned pass = (unsigned)hle_mainloop_iters;
    if (drawn.pass != pass) { drawn.before = drawn.pass + 1 == pass ? drawn.n : 0; drawn.pass = pass; drawn.n = 0; }
}
static int tiny(const R5900Reg128 *to, const uint8_t *shape)
{
    if (drawn.before < MANY) return 0;
    float m[4][4], e[3] = {0, 0, 0}, wide = 0;
    memcpy(m, to, 64);
    for (int j = 0; j < 3; j++) {
        const float lo = f(shape, BOX + 4 * j), hi = f(shape, BOX + 12 + 4 * j), half = (hi - lo) * .5f, mid = (hi + lo) * .5f;
        e[0] += fabsf(m[j][0] * half); e[1] += fabsf(m[j][1] * half); e[2] += fabsf(m[j][3] * half);
        wide += m[j][3] * mid;
    }
    const float near = (wide + m[3][3] - e[2]) * (float)tiny_px;
    return e[0] * 960 < near && e[1] * 544 < near;
}

/* The first half finds out all that can be known without writing anything of the game's: any core may do it, with a context of its own. The second half
 * writes it down, on the game's core and in the game's order: the packets follow each other. */
enum { IS_OUT, IS_TINY, IS_LATER, IS_DRAWN, IS_NOTHING, IS_GONE, IS_SPECK };      /* Found.how; nothing: it is hidden; gone: out of view, speck: too small, and how deep is not known */
enum { LIT = 1, LOOKED = 2 };                            /* Found.light: there is one; it was looked for */
typedef struct { R5900Reg128 to[4], turned[4], lit[4]; uint32_t light; } Kept;      /* the matrix to the picture (VF24-27), the turned one (VF08-11), its light (VF12-15) */
/* What only the picture is made of: the matrix to the picture, the light and the eye as the part sees them. Once there is a picture this is done four numbers at a time,
 * and the last bit may be another one: NEON rounds to the nearest number, the VU0 toward zero. 0: do it the exact way */
static int quick;                                        /* there is a picture, and the matrices in use are fine */
static inline V4 turn4(const V4 m[4], V4 v) { return MLA(MLA(MUL(m[0], v, 0), m[1], v, 1), m[2], v, 2); }      /* the first three columns */
static int judge_quick(const R5900Ctx *c, const uint8_t *n, const uint8_t *shape, Found *r, Kept *keep)
{
    const float *const world = (const float *)(const void *)(n + WORLD), *const turned = (const float *)(const void *)at(w(n, TURNED));
    const uint32_t flags = h(n, FLAGS);
    if (!(flags & HAS_WORLD) || !all_finite(world, 4)) return 0;
    V4 w4[4], m[4], to[4], t[4];
    for (int i = 0; i < 4; i++) w4[i] = LD(world + 4 * i);
    if (r->result == 1 || (tiny_px && drawn.before >= MANY)) {
        for (int i = 0; i < 4; i++) m[i] = LD((const float *)(const void *)&c->vu0.vf[20 + i]);
        for (int i = 0; i < 4; i++) { to[i] = MLA(turn4(m, w4[i]), m[3], w4[i], 3); ST((float *)(void *)&keep->to[i], to[i]); }
        if (tiny_px && tiny(keep->to, shape)) { r->how = IS_TINY; return 1; }
    }
    if ((flags & LATER) && !r->far) { r->how = IS_LATER; return 1; }
    if (!all_finite(turned, 4)) return 0;
    r->how = IS_DRAWN;
    if (r->result != 1) {                                /* wholly in view: the VU1 program that does not cut has another matrix */
        for (int i = 0; i < 4; i++) m[i] = LD((const float *)(const void *)&c->vu0.vf[16 + i]);
        for (int i = 0; i < 4; i++) ST((float *)(void *)&keep->to[i], MLA(turn4(m, w4[i]), m[3], w4[i], 3));
    }
    keep->light = 0;
    if (!(flags & NO_LIGHT) && !r->far) { keep->light = light_for((R5900Ctx *)(uintptr_t)c, n); r->light = LOOKED; }
    for (int i = 0; i < 4; i++) { t[i] = LD(turned + 4 * i); ST((float *)(void *)&keep->turned[i], t[i]); }
    const uint8_t *eye = at(gw(CAMERA)) + 288;
    ST((float *)(void *)&keep->lit[3], ADD(turn4(t, LD((const float *)(const void *)eye)), t[3])); keep->lit[3].w[3] = w(eye, 12);
    if (keep->light) {
        const uint8_t *l = at(keep->light);
        const float x = f(l, 32), y = f(l, 36), z = f(l, 40);
        r->light |= LIT;
        ST((float *)(void *)&keep->lit[0], ADD(turn4(t, LD((const float *)(const void *)l)), t[3])); keep->lit[0].w[3] = f2u(y);
        keep->lit[1].w[0] = f2u(x); keep->lit[1].w[1] = f2u(-z); keep->lit[1].w[2] = f2u(-z * y); keep->lit[1].w[3] = 0;
        keep->lit[2].w[0] = keep->lit[2].w[1] = keep->lit[2].w[2] = 0; keep->lit[2].w[3] = 0x3F800000u;
    }
    return 1;
}
static void judge(R5900Ctx *c, const uint8_t *n, const uint8_t *shape, Found *r, Kept *keep, int in)      /* in: all of it is in view; result, depth and far are known */
{
    r->light = 0;
    if (in && quick && judge_quick(c, n, shape, r, keep)) return;
    R5900Reg128 *const vf = c->vu0.vf;
    memcpy(&vf[28], n + WORLD, 64);
    zoe_vu0(c, 0x990);                                   /* VF24-27: from the part to the picture */
    const uint32_t flags = h(n, FLAGS);
    if (!in) {
        memcpy(&vf[1], hle_spr + 0x100, 16);
        memcpy(&vf[4], shape + BOX, 12); vf[4].w[3] = 0;
        memcpy(&vf[5], shape + BOX + 12, 12); vf[5].w[3] = 0;
        zoe_vu0(c, 0xAD8);                                   /* the eight corners, six bits each: beyond which edge */
        const uint32_t *vi = c->vu0.vi;
        uint32_t some = vi[2] | vi[3] | vi[18], all = vi[2] & vi[3] & (vi[18] >> 12) & vi[18] & 0xFFF;
        all &= all >> 6;
        const uint32_t near_i = fpu_cvt_w(vf[3].w[3]);
        r->depth = fpu_cvt_w(fpu_add(vf[6].w[3], vf[7].w[3]));
        const int far = V.far < near_i;
        r->far = (uint8_t)far;
        r->result = (far ? !(flags & (NOT_NEAR | FAR_TOO)) : (flags & NOT_NEAR) != 0) ? 2 : !some ? 0 : (all & 63) ? 2 : 1;
        if (r->result == 2) { r->how = IS_OUT; return; }
        if (quick && judge_quick(c, n, shape, r, keep)) return;
    }
    if (tiny_px && tiny(&vf[24], shape)) { r->how = IS_TINY; return; }
    const int far = r->far;
    if ((flags & LATER) && !far) { r->how = IS_LATER; return; }
    r->how = IS_DRAWN;
    if (flags & HAS_WORLD) memcpy(&vf[8], at(w(n, TURNED)), 64);
    else {                                               /* the matrix the other way round */
        memcpy(&vf[11], n + WORLD + 48, 16);
        zoe_vu0(c, 0xCD0);
        for (int i = 0; i < 3; i++) {
            for (int k = 0; k < 3; k++) vf[8 + i].w[k] = w(n + WORLD, 16 * k + 4 * i);
            vf[8 + i].w[3] = vf[8 + i].w[2];
        }
        zoe_vu0(c, 0xCE0);
    }
    keep->light = 0;
    if (!(flags & NO_LIGHT) && !far) { keep->light = light_for(c, n); r->light = LOOKED; }
    memcpy(&vf[15], at(gw(CAMERA)) + 288, 16);
    if (keep->light) {
        const uint8_t *l = at(keep->light);
        r->light |= LIT;
        memcpy(&vf[12], l, 16); memcpy(&vf[13], l + 32, 16);
        zoe_vu0(c, 0xCF8);
    } else zoe_vu0(c, 0xD40);
    if (r->result != 1) zoe_vu0(c, 0x910);               /* wholly in view: the VU1 program that does not cut */
    memcpy(keep->to, &vf[24], 64); memcpy(keep->turned, &vf[8], 128);
}
static int mate_busy;
static int exact_too = 1;                                /* 0: once there is a picture. The tests without one compare all of the game's memory */
static void depth_too(uint8_t *n)
{
    float kw[3];
    if (!V.fine || !all_finite((const float *)(n + WORLD), 4)) return;
    rows_w(kw, (const float *)(n + WORLD));
    const Exact x = exact(kw, (const float *)(n + WORLD), (const float *)(at(w(n, SHAPE)) + BOX));
    pw(n, DEPTH, x.depth_i); n[FAR] = (uint8_t)(V.far < x.near_i);
}
static int put(R5900Ctx *c, uint32_t a, uint8_t *n, const Found *r, const Kept *keep)      /* 0: ask the original (the first part of an object also opens the packet) */
{
    HLE_FID_SCOPE(9);
    if (r->how == IS_NOTHING) return 1;
    if (r->how >= IS_GONE) {                             /* nothing asks how deep a part is that is not drawn: found out with other numbers there */
        if (r->how == IS_SPECK) { if (!gw(OPEN)) return 0; drawn.n++; }
        if (exact_too) depth_too(n);
        if (h(n, RESULT) != r->result) { n[RESULT] = r->result; n[RESULT + 1] = 0; }
        return 1;
    }
    if (r->result == 2) { note(n, r); return 1; }
    if (!gw(OPEN)) return 0;
    note(n, r);
    drawn.n++;
    if (r->how == IS_TINY) return 1;
    if (r->how == IS_LATER) {                            /* drawn later, sorted by depth */
        uint32_t q = gw(QUEUES) + 832 + 4 * (r->depth & 63);
        pw(n, SLOT, gw(q));
        sw_(q, a);
        return 1;
    }
    const uint32_t light = keep->light, kind = light ? 2 : 1;
    uint8_t *o = at(gw(PACKET)), *cam = at(gw(CAMERA));
    if (gw(OPEN) == 1) {
        sw_(OPEN, 2);
        pw(o, 0, 0x10000009u); pw(o, 8, 0x01000101u); pw(o, 12, 0x6C090000u);
    }
    pw(o, 28, (uint32_t)(int32_t)(int16_t)h(n, FLAGS));
    if (r->light & LOOKED) { sw_(LIGHT_NOW, light); for (int i = 1; i < 4; i++) sw_(LIGHT_NOW + 4 * i, 0); }
    if (light) {
        memcpy(cam + 64, at(light) + 16, 16);
        memcpy(o + 96, &keep->lit[0], 48);
    }
    memcpy(o + 128, &keep->lit[3], 16);
    memcpy(o + 144, cam + 272, 16);
    pw(o, 16, gw(PROGRAMS + 8 * kind + (r->result == 1 ? 4 : 0)));
    memcpy(o + 32, keep->to, 64);
    uint32_t to = gw(PACKET) + 160, used = 0;
    if (light) {
        pw(o, 160, 0x10000001u); pw(o, 168, 0x01000101u); pw(o, 172, 0x6C010009u);
        memcpy(o + 176, cam + 64, 16);
        to += 32; used = 2;
    }
    uint32_t obj = w(n, ALTERED);
    if (obj) {                                           /* the game's own additions for this part */
        memcpy(&c->vu0.vf[28], n + WORLD, 64); memcpy(&c->vu0.vf[24], keep->to, 64); memcpy(&c->vu0.vf[8], keep->turned, 128);
        uint32_t t = w(at(obj), 4);
        c->r[4].d[0] = SX32(obj + (uint32_t)(int32_t)(int16_t)h(at(t), 16)); c->r[5].d[0] = SX32(to); c->r[6].d[0] = SX32(a);
        rc_dispatch(c, w(at(t), 20));
        const uint32_t q = (uint32_t)c->r[2].d[0];
        obj = w(n, ALTERED); t = w(at(obj), 4);
        to += q << 4; used += q;
        c->r[4].d[0] = SX32(obj + (uint32_t)(int32_t)(int16_t)h(at(t), 8)); c->r[5].d[0] = SX32(gw(PACKET) + 16); c->r[6].d[0] = SX32(a);
        rc_dispatch(c, w(at(t), 12));
        lamps_now();
    }
    uint8_t *e = at(to);
    pw(e, 0, 0x50000000u); pw(e, 4, w(at(w(n, SHAPE)), 104)); pw(e, 8, 0x14000015u); pw(e, 12, 0x14000000u);
    c->r[4].d[0] = SX32(used + 11);
    HLE_CALL(zoeSprFlush)(c);
    sw_(PACKET, (uint32_t)c->r[2].d[0]);
    return 1;
}
static int one(R5900Ctx *c, uint32_t a, uint8_t *n, const uint8_t *shape, Kind *k, int loose)      /* a part by itself; 0: ask the original */
{
    Found r;
    Kept keep;
    const int o = out_of_view(n, (const float *)(n + WORLD), shape, k, loose, &r);
    if (o == 1) { note(n, &r); return 1; }
    judge(c, n, shape, &r, &keep, o);
    return put(c, a, n, &r, &keep);
}

/* Going from part to part waits for the memory each time: where the next one is stands in this one. The city's tree is the same every frame,
 * and all its parts have their matrix, so the order of the last walk is kept. It is only a guess: every link is looked at again, many at
 * once, before it is used. Four large objects may be walked in the same frame, so a few trees are kept, and one place more than that:
 * with one too few each would push out the one that comes next. A new or changed tree's links are written down in the spare place, which only becomes a kept one
 * if the tree is worth it: one that is not leaves the others alone. */
enum { DEEP = 8192, KEEP = 4096, WORTH = 64, TREES = 6 };
static struct Seen { uint32_t part, next, child, shape; }      /* next: its two lowest bits are HAS_NONE and IS_HIDDEN */
    trees[TREES][KEEP], *seen = trees[0];      /* seen: the one in use */
enum { HAS_NONE = 1, IS_HIDDEN = 2 };                   /* its matrix comes from the part above it, each time; it is skipped, with all below it */
static uint16_t needs[TREES][KEEP], above[TREES][KEEP];  /* those with HAS_NONE, from the top down; of each part the one above it, KEEP: none */
static struct { uint32_t first, n, used, kinds, full, needs, restless, pass; uint32_t now[16]; } tree[TREES];  /* n 0: nothing kept; full: with something to draw; kinds 0: neither is known yet */
enum { KINDS = 64 };                                     /* the last one: any other */
static uint8_t kind_at[TREES][KEEP];
static uint32_t nseen, spare, walks, came;               /* came: the walk in which a new large tree was found: it may have left another one, so for a while all is looked at */
static uint16_t order[TREES][KEEP];                      /* the parts with something to draw, then the others */
static Kind last;                                        /* of the part before: many have the same */
/* The parts of a kept tree are judged in bunches by the game's core and, if it can be had, the fourth one, each taking the next bunch that nobody has. The
 * system may take the fourth core away in the middle of one for milliseconds: nobody waits for it, a bunch that is not done when its turn comes is judged once
 * more. It writes to nothing but its own Exec. */
enum { SELDOM = 8 };                                      /* what is at rest and out of view is looked at in one pass of so many: that it has begun to move is known up to 0.16 s late */
enum { BUNCH = 24, LINKS = 96, FREE = 0, TAKEN = 1, DONE = 2 };      /* parts to judge, others whose links are looked at; DONE + who */
struct Four { float b[6][4]; };                          /* the boxes of four parts, CX to HZ below */
struct Sums { uint32_t of[4][4]; };                      /* a sum of the matrix of each */
typedef struct { R5900Ctx c; Kind kind[KINDS]; Found found[KEEP]; Kept kept[KEEP]; uint32_t nkept, bad, nnews, news_done; uint16_t news_at[KEEP / 4]; float most[3]; struct Four news[KEEP / 4]; struct Sums new_sums[KEEP / 4]; } Exec;
static Exec *execs;                                      /* 0: the game's core, 1: its mate */
struct Sides { float n[3][2][4], e[3][2], view_w[4], view_a[3][4], far_from, near_to; };                   /* for x, y, z of the picture, + w and - w: above 0 both, or below 0 both, is out of view; what may be wrong */
static struct Job { const struct Seen *seen; const uint8_t *of; const uint16_t *order; struct Still *still; struct Sides sides; uint32_t mate, t, ok; uint32_t n, all, kinds, next, first, end, turn, brief; uint8_t state[KEEP / BUNCH + KEEP / LINKS + 2]; } jobs[2], *theirs = jobs;      /* bunches first..end-1 are links */
/* Two, because the fourth core may still be busy with a bunch of the walk before, one that nobody waits for: the next walk is then done without it */

/* Most of a city stands still, and most of it is out of view. So for each part of a kept tree the box round it is kept, its sides along the world's axes, and
 * four at a time are held against the sides of the picture: a tenth of the work of out_of_view(). `sum` says if the matrix is still the one it was made for; the
 * shape of a part does not change, and an eighth of them is looked at each time to be sure. */
enum { CX, CY, CZ, HX, HY, HZ };
static struct Still {
    struct Four four[KEEP / 4] __attribute__((aligned(32)));
    struct Sums sums[KEEP / 4] __attribute__((aligned(32)));
    uint8_t moves[KEEP / 4], was_gone[KEEP];             /* of four: one of them has moved lately; of one: RESULT says that it is out of view */
    uint32_t turn;      /* together: six long arrays would fight for the same places of the cache */
    float most[3];
    uint8_t box[KEEP][24];
} *still;                                                /* one for each tree */
#if defined(__arm__) && defined(__ARM_NEON)
static inline void sum_of(uint32_t to[4], const float *m)
{
    const uint32_t *q = (const uint32_t *)(const void *)m;
    uint32x4_t a = vld1q_u32(q), b = vld1q_u32(q + 4), c = vld1q_u32(q + 8), d = vld1q_u32(q + 12);
    a = vaddq_u32(vextq_u32(a, a, 1), b); c = vaddq_u32(vextq_u32(c, c, 1), d);
    vst1q_u32(to, veorq_u32(vaddq_u32(vextq_u32(a, a, 1), vshlq_n_u32(a, 5)), vsubq_u32(vextq_u32(c, c, 2), vshlq_n_u32(c, 11))));
}
#else
static inline void sum_of(uint32_t to[4], const float *m)
{
    uint32_t q[16], a[4], c[4];
    memcpy(q, m, 64);
    for (int i = 0; i < 4; i++) { a[i] = q[(i + 1) & 3] + q[4 + i]; c[i] = q[8 + ((i + 1) & 3)] + q[12 + i]; }
    for (int i = 0; i < 4; i++) to[i] = (a[(i + 1) & 3] + (a[i] << 5)) ^ (c[(i + 2) & 3] - (c[i] << 11));
}
#endif
static void still_at(struct Four *to, uint32_t k, float *most, const float *world, const float *box)      /* or it has moved: where is it now? */
{
    float (*const b)[4] = to->b, c[4], h[4], big[4];
    const V4 m0 = LD(world), m1 = LD(world + 4), m2 = LD(world + 8), m3 = LD(world + 12), lo = LD(box), hi = LAST3(box), mid = TIMES(ADD(lo, hi), .5f), half = ABS(TIMES(SUB(hi, lo), .5f)), sum = ADD(ABS(mid), half);
    const V4 a0 = ABS(m0), a1 = ABS(m1), a2 = ABS(m2);
    ST(c, MLA(MLA(MLA(m3, m0, mid, 0), m1, mid, 1), m2, mid, 2)); ST(h, MLA(MLA(MUL(a0, half, 0), a1, half, 1), a2, half, 2));
    ST(big, MLA(MLA(MLA(ABS(m3), a0, sum, 0), a1, sum, 1), a2, sum, 2));
    const int fine = all_finite(world, 4) && all_finite(box, 1) && all_finite(box + 2, 1) && big[0] < 1e15f && big[1] < 1e15f && big[2] < 1e15f;
    for (int a = 0; a < 3; a++) {
        b[CX + a][k] = fine ? c[a] : 0; b[HX + a][k] = fine ? h[a] : 1e30f;      /* that is neither out nor in */
        if (fine && big[a] > most[a]) most[a] = big[a];
    }
}
static void sides_now(struct Sides *to, const struct Still *s)             /* by the game's core, before the bunches */
{
    float v[4][4];
    for (int i = 0; i < 4; i++) ST(v[i], V.v[i]);
    for (int a = 0; a < 3; a++) for (int k = 0; k < 2; k++) {
        float e = fabsf(v[3][a]) + fabsf(v[3][3]);
        for (int i = 0; i < 3; i++) { to->n[a][k][i] = k ? v[i][a] - v[i][3] : v[i][a] + v[i][3]; e += (fabsf(v[i][a]) + fabsf(v[i][3])) * s->most[i]; }
        to->n[a][k][3] = k ? v[3][a] - v[3][3] : v[3][a] + v[3][3]; to->e[a][k] = e * (1 / 65536.f);
        if (!V.fine || !(e < 1e30f)) to->e[a][k] = 1e36f;
    }
    for (int i = 0; i < 4; i++) { to->view_w[i] = v[i][3]; if (i < 3) for (int a = 0; a < 4; a++) to->view_a[i][a] = fabsf(v[i][a]); }      /* its w, and how x, y and w grow */
    /* far: V.far is less than the nearest corner's w * scale + base; surely so, surely not */
    const float at_far = ((float)V.far - V.base) / V.scale, off = (fabsf((float)V.far) + fabsf(V.base) + 4) / fabsf(V.scale) * (1 / 8192.f) + 2 / fabsf(V.scale) + to->e[0][0];
    to->far_from = V.scale > 0 ? at_far + off : 1e36f; to->near_to = V.scale > 0 ? at_far - off : -1e36f;
    if (!(fabsf(to->far_from) < 1e30f && fabsf(to->near_to) < 1e30f)) { to->far_from = 1e36f; to->near_to = -1e36f; }
}
/* of four parts, a bit for each: 0-3 clearly out of view, 4-7 clearly in view, all of it, 8-11 far, 12-15 not far, 16-19 so small that it is not drawn (if it is in view) */
static uint32_t four(const struct Four *t, const struct Sides *s)
{
    const V4 x = LD(t->b[CX]), y = LD(t->b[CY]), z = LD(t->b[CZ]), hx = LD(t->b[HX]), hy = LD(t->b[HY]), hz = LD(t->b[HZ]);
    const float px = tiny_px && drawn.before >= MANY ? (float)tiny_px * .999f : -1;
#if defined(__arm__) && defined(__ARM_NEON)
    uint32x4_t out = vdupq_n_u32(0), in = vdupq_n_u32(~0u);
#pragma GCC unroll 3
    for (int a = 0; a < 3; a++) {
        const float32x4_t p = vld1q_f32(s->n[a][0]), q = vld1q_f32(s->n[a][1]), pa = vabsq_f32(p), qa = vabsq_f32(q);
        V4 d0 = ALL(p, 3), d1 = ALL(q, 3), r0 = vdupq_n_f32(s->e[a][0]), r1 = vdupq_n_f32(s->e[a][1]);
        d0 = MLA(d0, x, p, 0); d1 = MLA(d1, x, q, 0); r0 = MLA(r0, hx, pa, 0); r1 = MLA(r1, hx, qa, 0);
        d0 = MLA(d0, y, p, 1); d1 = MLA(d1, y, q, 1); r0 = MLA(r0, hy, pa, 1); r1 = MLA(r1, hy, qa, 1);
        d0 = MLA(d0, z, p, 2); d1 = MLA(d1, z, q, 2); r0 = MLA(r0, hz, pa, 2); r1 = MLA(r1, hz, qa, 2);
        const uint32x4_t over = more(d0, r0), under = more(vnegq_f32(d1), r1);
        out = vorrq_u32(out, vorrq_u32(vandq_u32(over, more(d1, r1)), vandq_u32(more(vnegq_f32(d0), r0), under)));
        in = vandq_u32(in, vandq_u32(over, under));
    }
    const V4 v = LD(s->view_w), a0 = LD(s->view_a[0]), a1 = LD(s->view_a[1]), a2 = LD(s->view_a[2]);
    V4 w = ALL(v, 3), rw = MUL(hx, a0, 3), rx = MUL(hx, a0, 0), ry = MUL(hx, a0, 1);
    w = MLA(w, x, v, 0); rw = MLA(rw, hy, a1, 3); rx = MLA(rx, hy, a1, 0); ry = MLA(ry, hy, a1, 1);
    w = MLA(w, y, v, 1); rw = MLA(rw, hz, a2, 3); rx = MLA(rx, hz, a2, 0); ry = MLA(ry, hz, a2, 1);
    w = MLA(w, z, v, 2);
    const V4 least = SUB(w, rw), limit = TIMES(least, px);
    const uint32x4_t far = more(least, vdupq_n_f32(s->far_from)), near = more(vdupq_n_f32(s->near_to), least), speck = vandq_u32(more(limit, TIMES(rx, 960)), more(limit, TIMES(ry, 544)));
    const uint16x8_t oi = vcombine_u16(vmovn_u32(out), vmovn_u32(in)), fn = vcombine_u16(vmovn_u32(far), vmovn_u32(near));
    const uint8x16_t all = vcombine_u8(vmovn_u16(oi), vmovn_u16(fn)), bit = vreinterpretq_u8_u64(vdupq_n_u64(0x8040201008040201ull));
    uint8x16_t m = vandq_u8(all, bit);
    uint8x8_t s8 = vand_u8(vmovn_u16(vcombine_u16(vmovn_u32(speck), vcreate_u16(0))), vget_low_u8(bit));
    uint8x8_t b = vpadd_u8(vget_low_u8(m), vget_high_u8(m)), e = vpadd_u8(s8, s8);
    b = vpadd_u8(b, e); b = vpadd_u8(b, b);
    return vget_lane_u32(vreinterpret_u32_u8(b), 0) & 0xFFFFFF;
#else
    uint32_t bits = 0;
    for (int j = 0; j < 4; j++) {
        int out = 0, in = 1;
        for (int a = 0; a < 3; a++) {
            float d[2], r[2];
            for (int k = 0; k < 2; k++) {
                const float *n = s->n[a][k];
                d[k] = n[3] + x.f[j] * n[0] + y.f[j] * n[1] + z.f[j] * n[2];
                r[k] = s->e[a][k] + hx.f[j] * fabsf(n[0]) + hy.f[j] * fabsf(n[1]) + hz.f[j] * fabsf(n[2]);
            }
            if ((d[0] > r[0] && d[1] > r[1]) || (-d[0] > r[0] && -d[1] > r[1])) out = 1;
            if (!(d[0] > r[0] && -d[1] > r[1])) in = 0;
        }
        const float w = s->view_w[3] + x.f[j] * s->view_w[0] + y.f[j] * s->view_w[1] + z.f[j] * s->view_w[2];
        float g[4];
        for (int a = 0; a < 4; a++) g[a] = hx.f[j] * s->view_a[0][a] + hy.f[j] * s->view_a[1][a] + hz.f[j] * s->view_a[2][a];
        const float least = w - g[3];
        bits |= (uint32_t)(out | in << 4 | (least > s->far_from) << 8 | (least < s->near_to) << 12 | (g[0] * 960 < least * px && g[1] * 544 < least * px) << 16) << j;
    }
    return bits;
#endif
}
static uint32_t moved4(const struct Sums *t, uint32_t to[4][4], const float *const m[4], uint32_t n)      /* which of the four have another matrix than before; to: the new sums */
{
#if defined(__arm__) && defined(__ARM_NEON)
    uint32x2_t d[4];
    for (uint32_t k = 0; k < 4; k++) {
        const uint32_t *q = (const uint32_t *)(const void *)m[k < n ? k : 0];
        uint32x4_t a = vld1q_u32(q), b = vld1q_u32(q + 4), c = vld1q_u32(q + 8), e = vld1q_u32(q + 12);
        a = vaddq_u32(vextq_u32(a, a, 1), b); c = vaddq_u32(vextq_u32(c, c, 1), e);
        const uint32x4_t s = veorq_u32(vaddq_u32(vextq_u32(a, a, 1), vshlq_n_u32(a, 5)), vsubq_u32(vextq_u32(c, c, 2), vshlq_n_u32(c, 11)));
        vst1q_u32(to[k], s);
        const uint32x4_t x = veorq_u32(s, vld1q_u32(t->of[k]));
        d[k] = vorr_u32(vget_low_u32(x), vget_high_u32(x));
    }
    const uint32x4_t any = vcombine_u32(vpmax_u32(d[0], d[1]), vpmax_u32(d[2], d[3]));
    const uint16x4_t m16 = vand_u16(vmovn_u32(vtstq_u32(any, any)), vcreate_u16(0x0008000400020001ull)), two = vpadd_u16(m16, m16);
    return vget_lane_u16(vpadd_u16(two, two), 0) & ((1u << n) - 1);
#else
    uint32_t bits = 0;
    for (uint32_t k = 0; k < n; k++) { sum_of(to[k], m[k]); if (memcmp(to[k], t->of[k], 16)) bits |= 1u << k; }
    return bits;
#endif
}
static inline uint32_t marks(const uint8_t *n) { const uint32_t e = (h(n, FLAGS) & (HIDDEN | HAS_WORLD)) ^ HAS_WORLD; return (e & HIDDEN) | e >> 7; }
static void bunch(Exec *x, struct Job *job, uint32_t b)
{
    const uint32_t n = job->n, end = (b + 1) * BUNCH < n ? (b + 1) * BUNCH : n;
    const uint16_t *const full = job->order;
#define LINKED(p, s) (((w(p, NEXT) | marks(p)) ^ (s)->next) | (w(p, CHILD) ^ (s)->child) | (w(p, SHAPE) ^ (s)->shape))
    if (b >= job->first) {
        const int brief = job->brief && (b ^ job->turn) & (SELDOM - 1);
        uint32_t bad = 0, i = n + (b - job->first) * LINKS;
        const uint32_t to = i + LINKS < job->all ? i + LINKS : job->all;
        for (; i < to; i++) {
            const struct Seen *s = &job->seen[full[i]];
            if (brief) {                                 /* a building that begins to fall leaves the city by one such link: these are looked at in every pass */
                if (i + 8 < job->all) __builtin_prefetch(at(job->seen[full[i + 8]].part) + CHILD);
                const uint8_t *p = at(s->part);
                bad |= (w(p, NEXT) ^ (s->next & ~3u)) | (w(p, CHILD) ^ s->child);
                continue;
            }
            if (i + 8 < job->all) { const struct Seen *s8 = &job->seen[full[i + 8]]; const uint8_t *p = at(s8->part); __builtin_prefetch(p + CHILD); __builtin_prefetch(p + FLAGS); __builtin_prefetch(at(s8->shape) + STRIPS); }
            bad |= LINKED(at(s->part), s) | (s->next & IS_HIDDEN ? 0 : h(at(s->shape), STRIPS));
        }
        if (bad) x->bad = 1;
        return;
    }
    struct Still *const st = job->still;
    for (uint32_t i = b * BUNCH; i < end; i += 4) {
        struct Four *t = &st->four[i / 4];               /* the mate changes nothing in it: what has moved goes to `news`, for the game's core to write down */
        const uint32_t some = end - i < 4 ? end - i : 4;
        const float *m[4];
        uint32_t sum[4][4], bad = 0, is = 0;
        __builtin_prefetch(t + 2); __builtin_prefetch((const char *)(t + 2) + 32); __builtin_prefetch((const char *)(t + 2) + 64);
        int all = !job->brief || st->moves[i / 4] || !((i / 4 ^ job->turn) & (SELDOM - 1));
        if (!all) {                                      /* where these four were the last time: only what is in view there is looked at */
            is = four(t, &job->sides);
            uint32_t seen4 = ~is & ((1u << some) - 1);
            for (uint32_t q = seen4; q; q &= q - 1) { const uint8_t *p = at(job->seen[full[i + (uint32_t)__builtin_ctz(q)]].part); __builtin_prefetch(p + WORLD); __builtin_prefetch(p + WORLD + 32); __builtin_prefetch(p + CHILD); __builtin_prefetch(p + FLAGS); }
            for (; seen4 && !all; seen4 &= seen4 - 1) {
                const uint32_t k = (uint32_t)__builtin_ctz(seen4);
                const struct Seen *s = &job->seen[full[i + k]];
                const uint8_t *p = at(s->part);
                bad |= LINKED(p, s);
                m[k] = (const float *)(p + WORLD);
                sum_of(sum[k], m[k]);
                all = memcmp(sum[k], st->sums[i / 4].of[k], 16) != 0;
            }
            if (bad) { x->bad = 1; return; }
        }
        if (all) {
            for (uint32_t k = 0; k < some; k++) {
                if (i + k + 4 < job->all) { const struct Seen *s = &job->seen[full[i + k + 4]]; const uint8_t *p = at(s->part); __builtin_prefetch(p + WORLD); __builtin_prefetch(p + WORLD + 32); __builtin_prefetch(p + CHILD); __builtin_prefetch(p + FLAGS); }
                const struct Seen *s = &job->seen[full[i + k]];
                const uint8_t *p = at(s->part);
                bad |= LINKED(p, s);
                m[k] = (const float *)(p + WORLD);
                if (!((i + k + job->turn) & 7)) { const uint8_t *shape = at(s->shape); bad |= !h(shape, STRIPS) || memcmp(shape + BOX, st->box[i + k], 24); }
            }
            if (bad) { x->bad = 1; return; }
            const uint32_t moved = moved4(&st->sums[i / 4], sum, m, some);
            struct Sums *u = &st->sums[i / 4];
            if (moved && x != &execs[0]) { x->news[x->nnews] = *t; t = &x->news[x->nnews]; x->new_sums[x->nnews] = *u; u = &x->new_sums[x->nnews]; x->news_at[x->nnews++] = (uint16_t)(i / 4); }
            for (uint32_t q = moved; q; q &= q - 1) {
                const uint32_t k = (uint32_t)__builtin_ctz(q);
                float box[7];
                memcpy(box, st->box[i + k], 24);
                still_at(t, k, x != &execs[0] ? x->most : st->most, m[k], box);
                memcpy(u->of[k], sum[k], 16);
            }
            if (st->moves[i / 4] != (moved != 0)) st->moves[i / 4] = moved != 0;
            is = four(t, &job->sides);
        }
        for (uint32_t k = 0; k < some; k++) {
            Found *r = &x->found[i + k];
            const uint32_t me = is >> k & 0x11111;
            r->result = 2; r->how = IS_GONE;
            if (me & 1 && !all) continue;
            const struct Seen *s = &job->seen[full[i + k]];
            if (s->next & IS_HIDDEN) { r->how = IS_NOTHING; continue; }
            if (me & 1) continue;
            const uint8_t *p = at(s->part), *shape;
            int in = 0;
            if ((me & 0x10) && (me & 0x1100)) {
                const uint32_t flags = h(p, FLAGS);
                if (me & 0x100 ? !(flags & (NOT_NEAR | FAR_TOO)) : (flags & NOT_NEAR) != 0) continue;
                r->result = 0;
                if (me & 0x10000) { r->how = IS_SPECK; continue; }
                shape = at(s->shape);
                float kw[3];
                rows_w(kw, m[k]);
                const Exact e = exact(kw, m[k], (const float *)(shape + BOX));
                if (e.depth < 0x7149F2CAu && e.near < 0x7149F2CAu) { r->depth = e.depth_i; r->far = V.far < e.near_i; in = r->far == (me >> 8 & 1); }
            }
            shape = at(s->shape);
            if (!in) {
                r->how = IS_OUT;
                in = out_of_view(p, m[k], shape, &x->kind[job->of[full[i + k]]], 0, r);
                if (in == 1) continue;
            }
            r->more = x->nkept;
            judge(&x->c, p, shape, r, &x->kept[x->nkept], in);
            if (r->how == IS_DRAWN) x->nkept++;
        }
    }
}
static void ready(Exec *x, const struct Job *job, const R5900Ctx *c)
{
    x->c.ram = c->ram; x->c.ram_mask = c->ram_mask; x->c.fcr31 = c->fcr31; x->c.vu0 = c->vu0; x->nkept = x->bad = x->nnews = x->news_done = 0;
    for (int i = 0; i < 3; i++) x->most[i] = 0;
    for (uint32_t i = 0; i < job->kinds; i++) unused(&x->kind[i]);
    unused(&x->kind[KINDS - 1]);
}
static void take(int who, struct Job *job, uint32_t most)
{
    Exec *x = &execs[who];
    for (uint32_t b; most-- && (b = __atomic_fetch_add(&job->next, 1, __ATOMIC_ACQ_REL)) < job->end;) {
        job->state[b] = TAKEN;
        bunch(x, job, b);
        __atomic_store_n(&x->news_done, x->nnews, __ATOMIC_RELEASE);      /* all of these are written: one of a bunch that is not done yet may be half there */
        __atomic_store_n(&job->state[b], (uint8_t)(DONE + who), __ATOMIC_RELEASE);
    }
}
static void mate(void) { take(1, theirs, ~0u); __atomic_store_n(&mate_busy, 0, __ATOMIC_RELEASE); }
/* A pass walks the trees of the one before, nearly always, and its first walk, a small one, has all they are looked at with: the game's own work is done by then, nothing
 * moves any more. So the mate gets the large ones there, milliseconds before their turn comes. What it was made with is kept: if a walk has another view, light or
 * matrix, it is done as if there was nothing. */
enum { AHEAD = 3 };
static struct Job early[AHEAD];
static struct Key { uint32_t vf[32], scale[2], far, camera, eye[4], before, lamps; } early_key;
static uint32_t nearly, early_pass;
static void key_now(struct Key *k, const R5900Ctx *c)
{
    memcpy(k->vf, &c->vu0.vf[16], 128); memcpy(k->scale, hle_spr + 0x100, 8); k->far = V.far; k->camera = gw(CAMERA); memcpy(k->eye, at(k->camera) + 288, 16);
    k->before = drawn.before; k->lamps = lamps_new;
}
static void mate_early(void) { for (uint32_t i = 0; i < nearly; i++) take((int)early[i].mate, &early[i], ~0u); zoe_effects_mate(); __atomic_store_n(&mate_busy, 0, __ATOMIC_RELEASE); }
int zoe_mate_run(void (*fn)(void)) __attribute__((weak));      /* the Vita's: starts it on core 3; 0: there is none */

static int own_matrices(uint32_t t, const uint8_t *now)  /* of the parts with HAS_NONE; 0: a link has changed */
{
    const struct Seen *const seen = trees[t];
    for (uint32_t i = 0; i < tree[t].needs; i++) {       /* if a link has changed this is done again */
        const struct Seen *s = &seen[needs[t][i]];
        const uint32_t up = above[t][needs[t][i]];
        uint8_t *p = at(s->part);
        const uint8_t *from = up == KEEP ? now : at(seen[up].part) + WORLD;
        float m[4][4];
        if (LINKED(p, s) || !all_finite((const float *)from, 4) || !all_finite((const float *)(p + OWN), 4)) return 0;
        product(m, from, p + OWN); memcpy(p + WORLD, m, 64);
    }
    return 1;
}
static void job_for(struct Job *job, uint32_t t, uint32_t turn)
{
    const uint32_t n = tree[t].full, all = tree[t].n;
    job->t = t; job->still = &still[t]; job->turn = turn; job->brief = quick && walks - came > 12;
    sides_now(&job->sides, job->still);
    job->seen = trees[t]; job->of = kind_at[t]; job->order = order[t]; job->n = n; job->all = all; job->kinds = tree[t].kinds; job->next = 0;
    job->first = (n + BUNCH - 1) / BUNCH; job->end = job->first + (all - n + LINKS - 1) / LINKS;
    memset(job->state, FREE, job->end);
}
static int marks_now(uint32_t t);
static void ahead(R5900Ctx *c)                           /* in the first walk of a pass */
{
    const uint32_t pass = (uint32_t)hle_mainloop_iters;
    if (early_pass == pass) return;
    early_pass = pass;
    if (!with_mate || !execs || __atomic_load_n(&mate_busy, __ATOMIC_ACQUIRE)) { for (uint32_t i = 0; i < nearly; i++) early[i].ok = 0; return; }
    nearly = 0;
    if (!quick) return;
    tiny_pass();
    lamps_now();
    key_now(&early_key, c);
    for (uint32_t from = 0; nearly < AHEAD;) {           /* in the order of the last pass */
        uint32_t t = TREES;
        for (uint32_t i = 0; i < TREES; i++) if (tree[i].n && tree[i].kinds && tree[i].pass + 1 == pass && tree[i].used > from && (t == TREES || tree[i].used < tree[t].used)) t = i;
        if (t == TREES) break;
        from = tree[t].used;
        if ((tree[t].restless && !marks_now(t)) || !own_matrices(t, (const uint8_t *)tree[t].now)) continue;
        struct Job *const job = &early[nearly];
        job_for(job, t, still[t].turn++);
        job->mate = 2 + nearly++; job->ok = 1;
        ready(&execs[job->mate], job, c);
    }
    if (!zoe_effects_ahead(c) && !nearly) return;
    mate_busy = 1;
    __sync_synchronize();
    if (!zoe_mate_run) mate_early();                     /* the PC's: all of it */
    else if (!zoe_mate_run(mate_early)) { mate_busy = 0; for (uint32_t i = 0; i < nearly; i++) early[i].ok = 0; }
}
static struct Job *early_for(const R5900Ctx *c, uint32_t t, const uint8_t *now, uint32_t *turn)
{
    for (uint32_t i = 0; i < nearly; i++) if (early[i].ok && early[i].t == t) {
        struct Key k;
        early[i].ok = 0;
        *turn = early[i].turn;                           /* each turn looks at other parts: none is left out */
        lamps_now();
        key_now(&k, c);
        return tree[t].pass + 1 == early_pass && early_pass == (uint32_t)hle_mainloop_iters && !memcmp(&k, &early_key, sizeof k) && !memcmp(now, tree[t].now, 64) ? &early[i] : NULL;
    }
    *turn = still[t].turn++;
    return NULL;
}

static int is_early(uint32_t t) { for (uint32_t i = 0; i < nearly; i++) if (early[i].ok && early[i].t == t && tree[t].pass + 1 == early_pass) return 1; return 0; }

static int again(R5900Ctx *c, uint32_t t, const uint8_t *now)      /* the kept tree t; 0: it has changed, nothing is done yet */
{
    uint32_t n = 0, bad = 0, turn = 0;
    struct Job *job = tree[t].kinds ? early_for(c, t, now, &turn) : NULL;
    seen = trees[t]; nseen = tree[t].n; tree[t].used = walks; tree[t].pass = (uint32_t)hle_mainloop_iters; memcpy(tree[t].now, now, 64);
    if (!job && !own_matrices(t, now)) { tree[t].n = 0; return 0; }
    uint8_t *of = kind_at[t];
    uint16_t *const full = order[t];
    if (!tree[t].kinds) {
        const uint8_t *has[KINDS];
        uint32_t m = 0, q;
        for (uint32_t i = 0; i < nseen; i++) if (!(seen[i].next & IS_HIDDEN && seen[i].child) && h(at(seen[i].shape), STRIPS)) full[n++] = (uint16_t)i;
        tree[t].full = n;
        for (uint32_t i = 0; i < nseen; i++) if ((seen[i].next & IS_HIDDEN && seen[i].child) || !h(at(seen[i].shape), STRIPS)) full[n++] = (uint16_t)i;
        for (uint32_t i = 0; i < tree[t].full; i++) {
            const uint8_t *p = at(seen[full[i]].part) + WORLD;
            for (q = 0; q < m && memcmp(has[q], p, 48); q++) {}
            if (q == m && m < KINDS - 1) has[m++] = p;
            of[full[i]] = (uint8_t)q;                    /* KINDS - 1 if there was no room */
        }
        tree[t].kinds = m + 1;
        if (!execs && !((execs = calloc(2 + AHEAD, sizeof *execs)) && (still = calloc(TREES, sizeof *still)))) rt_fatal(c, "zoe_parts: no memory", tree[t].first, n);
        memset(still[t].most, 0, sizeof still[t].most); memset(still[t].moves, 1, sizeof still[t].moves); memset(still[t].was_gone, 0, sizeof still[t].was_gone);
        for (uint32_t i = 0; i < tree[t].full; i++) {
            const struct Seen *s = &seen[full[i]];
            memcpy(still[t].box[i], at(s->shape) + BOX, 24);
            float box[7];
            memcpy(box, still[t].box[i], 24);
            still_at(&still[t].four[i / 4], i & 3, still[t].most, (const float *)(at(s->part) + WORLD), box);
            sum_of(still[t].sums[i / 4].of[i & 3], (const float *)(at(s->part) + WORLD));
        }
    }
    n = tree[t].full;
    if (job) ready(&execs[0], job, c);
    else {
        const int idle = !__atomic_load_n(&mate_busy, __ATOMIC_ACQUIRE);
        job = idle || theirs == &jobs[1] ? &jobs[0] : &jobs[1];
        tiny_pass();
        lamps_now();
        job_for(job, t, turn);
        job->mate = 1;
        ready(&execs[0], job, c);
        if (with_mate && idle && job->end >= 4) {
            ready(&execs[1], job, c);
            theirs = job;
            mate_busy = 1;
            __sync_synchronize();
            if (!zoe_mate_run) { take(1, job, job->end / 2); mate_busy = 0; }      /* the PC's: half of them the mate's way */
            else if (!zoe_mate_run(mate)) mate_busy = 0;
        }
    }
    take(0, job, ~0u);
    uint8_t who[sizeof job->state], theirs_too = 0;
    for (uint32_t b = 0; b < job->end; b++) {
        who[b] = __atomic_load_n(&job->state[b], __ATOMIC_ACQUIRE);
        if (who[b] < DONE) { bunch(&execs[0], job, b); who[b] = DONE; }
        bad |= execs[who[b] - DONE].bad; theirs_too |= who[b] != DONE;
    }
    if (bad) { tree[t].n = 0; return 0; }
    if (theirs_too) {
        const Exec *x = &execs[job->mate];
        const uint32_t news = __atomic_load_n(&x->news_done, __ATOMIC_ACQUIRE);
        for (uint32_t i = 0; i < news; i++) if (who[x->news_at[i] * 4u / BUNCH] != DONE) { job->still->four[x->news_at[i]] = x->news[i]; job->still->sums[x->news_at[i]] = x->new_sums[i]; }
        for (int a = 0; a < 3; a++) if (x->most[a] > job->still->most[a]) job->still->most[a] = x->most[a];
    }
    for (uint32_t i = 0; i < n; i++) {
        const Exec *x = &execs[who[i / BUNCH] - DONE];
        const Found *r = &x->found[i];
        uint8_t *const was = &still[t].was_gone[i];
        if (r->how == IS_GONE && *was && quick) continue;
        *was = r->how == IS_GONE;
        const struct Seen *s = &seen[full[i]];
        if (i + 6 < n && x->found[i + 6].how != IS_GONE) __builtin_prefetch(at(seen[full[i + 6]].part) + FLAGS);
        if (!put(c, s->part, at(s->part), r, &x->kept[r->how == IS_DRAWN ? r->more : 0])) original(c, s->part, at(s->part), now);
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
        if (flags & HIDDEN) continue;
        const uint8_t *shape = at(w(n, SHAPE));
        int empty = !h(shape, STRIPS), whole = 1;
        if (!(flags & HAS_WORLD)) {
            float m[4][4];
            whole = all_finite(now, 4) && all_finite(n + OWN, 4);
            if (whole) { product(m, now, n + OWN); memcpy(n + WORLD, m, 64); }
        }
        if (!whole || (!empty && !one(c, a, n, shape, &last, 1))) original(c, a, n, now);
        if (child) walk(c, child, n + WORLD, k);
    }
}

static int links(R5900Ctx *c, uint32_t t, uint32_t first, uint32_t up, uint32_t to)      /* writes the tree down as t, in walk()'s order; 0: it is too large */
{
    uint32_t k = to;
    for (uint32_t n = first; n; n = w(at(n), NEXT)) {
        if (k == DEEP) rt_fatal(c, "zoe_parts: too many parts", first, k);
        line[k++] = n;
    }
    while (k > to) {
        const uint32_t a = line[--k];
        if (k >= to + 3) { const uint8_t *p = at(line[k - 3]); __builtin_prefetch(p + CHILD); __builtin_prefetch(p + FLAGS); }
        const uint8_t *n = at(a);
        const uint32_t child = w(n, CHILD), mark = marks(n), me = nseen;
        if (me == KEEP) return 0;
        seen[nseen++] = (struct Seen){a, w(n, NEXT) | mark, child, w(n, SHAPE)};
        if (mark & IS_HIDDEN) continue;
        above[t][me] = (uint16_t)up;
        if (mark) needs[t][tree[t].needs++] = (uint16_t)me;
        if (child && !links(c, t, child, me, k)) return 0;
    }
    return 1;
}
/* The pieces of a building that comes down are shown and hidden, a few of them in every other pass. For a piece with nothing below it that changes nothing else that is
 * kept: a tree where it has happened is looked through before each walk. 0: something else has changed */
static int marks_now(uint32_t t)
{
    struct Seen *const s = trees[t];
    const uint32_t n = tree[t].n;
    uint32_t other = 0, bad = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (i + 6 < n) { const uint8_t *q = at(s[i + 6].part); __builtin_prefetch(q + CHILD); __builtin_prefetch(q + FLAGS); }
        const uint32_t x = LINKED(at(s[i].part), &s[i]), may = s[i].child ? HAS_NONE : HAS_NONE | IS_HIDDEN;
        bad |= x & ~may;
        if (x & may) { s[i].next ^= x & may; other = 1; }
    }
    if (bad) return 0;
    if (other) { tree[t].needs = 0; for (uint32_t i = 0; i < n; i++) if ((s[i].next & (HAS_NONE | IS_HIDDEN)) == HAS_NONE) needs[t][tree[t].needs++] = (uint16_t)i; }
    return 1;
}
static int fast(R5900Ctx *c, uint32_t first, const uint8_t *now)      /* 0: not a tree to keep */
{
    uint32_t t = 0, restless = 0;
    while (t < TREES && !(tree[t].n && tree[t].first == first)) t++;
    if (t < TREES) {
        if (!(tree[t].restless && !is_early(t) && !marks_now(t)) && again(c, t, now)) return 1;
        const uint32_t n = tree[t].n = nseen;            /* again() has let it go: was it only this? */
        if (!tree[t].restless && n && marks_now(t)) { tree[t].restless = 1; if (again(c, t, now)) return 1; }
        restless = tree[t].restless; tree[t].n = 0;
    }
    t = spare;
    seen = trees[t]; nseen = tree[t].needs = 0;
    if (!links(c, t, first, KEEP, 0) || nseen < WORTH) return 0;
    came = walks;
    tree[t].first = first; tree[t].n = nseen; tree[t].used = walks; tree[t].kinds = 0; tree[t].restless = restless;
    for (uint32_t i = 0; i < TREES; i++) if (!tree[i].n) { spare = i; break; } else if (tree[i].used < tree[spare].used) spare = i;
    tree[spare].n = 0;
    return again(c, t, now);
}

HLE_FN(zoeParts)
{
    HLE_FID_SCOPE(10);
    uint32_t now[16];
    const uint8_t *k = hle_spr + 0x100;
    memcpy(now, &c->vu0.vf[28], 64);
    float view[4][4];
    memcpy(view, &c->vu0.vf[20], 64);
    V.scale = f(k, 0); V.base = f(k, 4); V.most = 1e20f; V.far = w(hle_spr, 0x134) >> 1;
    V.fine = all_finite(view, 4) && all_finite(k, 1);
    for (int i = 0; i < 4; i++) {
        V.v[i] = LD(view[i]); V.w[i] = view[i][3];
        const V4 s = ABS(V.v[i]);
        V.size[i] = TIMES(ADD(s, ALL(s, 3)), 1 / 131072.f);          /* about twenty roundings, of 2^-23 at most */
    }
    uint32_t first = (uint32_t)c->r[4].d[0];
    walks++;
    exact_too = !zoe_short_sprites && !fast_test;
    quick = !exact_too && V.fine && all_finite((const float *)(const void *)&c->vu0.vf[16], 4) && all_finite((const float *)(const void *)(at(gw(CAMERA)) + 288), 1);
    ahead(c);
    if (!fast(c, first, (const uint8_t *)now)) { unused(&last); tiny_pass(); lamps_now(); walk(c, first, (const uint8_t *)now, 0); }
    memcpy(&c->vu0.vf[28], now, 64);
}
