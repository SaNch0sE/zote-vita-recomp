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
static inline Exact exact(const Kind *k, const float *world, const float *box)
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
        : [d] "=r"(r.depth), [di] "=r"(r.depth_i), [n] "=r"(r.near), [ni] "=r"(r.near_i) : [b] "r"(box), [k] "r"(k->w), [t] "r"(world + 12), [v] "r"(V.w), "m"(*(const float (*)[6])box), "m"(*k), "m"(*(const float (*)[4])(world + 12)), "m"(V)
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
static Exact exact(const Kind *k, const float *world, const float *a)
{
    float t = V.w[0] * world[12];
    t = t + V.w[1] * world[13]; t = t + V.w[2] * world[14]; t = t + V.w[3] * world[15];
    const float x0 = k->w[0] * a[0], x1 = k->w[0] * a[3], y0 = k->w[1] * a[1], y1 = k->w[1] * a[4], z0 = k->w[2] * a[2], z1 = k->w[2] * a[5];
    const float first = ((x0 + y0) + z0) + t, fifth = ((x1 + y1) + z1) + t;
    float least = (((x0 < x1 ? x0 : x1) + (y0 < y1 ? y0 : y1)) + (z0 < z1 ? z0 : z1)) + t;
    if (least > V.most) least = V.most;
#define NOT_BELOW_0(e) ({ float x_ = (e); x_ > 0 ? x_ : 0; })
    const float d = NOT_BELOW_0(first * V.scale + V.base) + NOT_BELOW_0(fifth * V.scale + V.base), near = NOT_BELOW_0(least * V.scale + V.base);
    return (Exact){f2u(d), fpu_cvt_w(f2u(d)), f2u(near), fpu_cvt_w(f2u(near))};
}
#endif

#define OPEN 0x004DBB08u                                 /* parts so far in this packet: 0, 1, more */
typedef struct { uint32_t depth; uint8_t far, result, how, light; uint32_t more; } Found;      /* of one part; more: its place in Exec.kept */
static void note(uint8_t *n, const Found *r) { pw(n, DEPTH, r->depth); n[FAR] = r->far; n[RESULT] = r->result; n[RESULT + 1] = 0; }
static int out_of_view(const uint8_t *n, const float *world, const uint8_t *shape, Kind *k, int loose, Found *to)     /* 1: it is; 2: all of it is in view, judge() has the rest to do; 0: judge() has to find out */
{
    const float *box = (const float *)(shape + BOX);
    Look r = look(k, world, box);
    if (!is_kind(r) && loose && gw(OPEN)) return 0;      /* its own turn, as each falling piece has: visible() finds out at once */
    Exact x = exact(k, world, box);
    if (!is_kind(r)) {
        if (!V.fine || !memcmp(k->row, world, 48) || !all_finite(world, 3)) return 0;
        kind_of(k, world);
        r = look(k, world, box); x = exact(k, world, box);
        if (!is_kind(r)) return 0;
    }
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

static uint32_t light_for(R5900Ctx *c, const uint8_t *n)     /* the first light that reaches it; also on core 3 */
{
    const uint8_t *mid = n + MIDDLE;
    const int fine = all_finite((const float *)mid, 1);
    uint32_t l = gw(LIGHTS), found = 0;
    for (; l; l = w(at(l), 52)) {
        const uint8_t *p = at(l);
        if (!(p[57] & 2)) continue;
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
        if (F(dist) < F(r)) { found = l; break; }
    }
    return found;
}

/* Is it smaller than so many pixels of the 960 across? By the box round it, so never too small a number. Nothing of the game asks what was drawn: its depth
 * and whether it is in view are noted before. Only where much is drawn: the pass before had MANY parts in view, these included.
 * --tiny N: the limit, 0: draw all. */
enum { MANY = 250 };
static int tiny_px = 6, with_mate = 1;                   /* --mate 0: without core 3 */
static struct { unsigned pass, n, before; } drawn;
int zoe_parts_arg(int argc, char **argv, int *i)
{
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
static int tiny_kind(const Kind *k, const float *world, const uint8_t *shape)      /* the same of what the kind knows, before there is a matrix */
{
    if (drawn.before < MANY) return 0;
    const V4 a = LD((const float *)(shape + BOX)), b = LAST3((const float *)(shape + BOX)), half = TIMES(SUB(b, a), .25f), mid = TIMES(ADD(a, b), .25f), t = LD(world + 12);
    V4 e = ABS(MUL(ADD(k->p[0], k->q[0]), half, 0)), w = MUL(SUB(k->p[0], k->q[0]), mid, 0), we = ABS(MUL(SUB(k->p[0], k->q[0]), half, 0));      /* x and y; w in every place */
    e = ADD(e, ABS(MUL(ADD(k->p[1], k->q[1]), half, 1))); w = MLA(w, SUB(k->p[1], k->q[1]), mid, 1); we = ADD(we, ABS(MUL(SUB(k->p[1], k->q[1]), half, 1)));
    e = ADD(e, ABS(MUL(ADD(k->p[2], k->q[2]), half, 2))); w = MLA(w, SUB(k->p[2], k->q[2]), mid, 2); we = ADD(we, ABS(MUL(SUB(k->p[2], k->q[2]), half, 2)));
    const V4 m = MLA(MLA(MLA(MUL(V.v[0], t, 0), V.v[1], t, 1), V.v[2], t, 2), V.v[3], t, 3);
    float ex[4], wx[4];
    ST(ex, e); ST(wx, SUB(ADD(w, ALL(m, 3)), we));
    return ex[0] * 960 < wx[0] * (float)tiny_px && ex[1] * 544 < wx[0] * (float)tiny_px;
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
enum { IS_OUT, IS_TINY, IS_LATER, IS_DRAWN };            /* Found.how */
enum { LIT = 1, LOOKED = 2 };                            /* Found.light: there is one; it was looked for */
typedef struct { R5900Reg128 to[4], turned[4], lit[4]; uint32_t light; } Kept;      /* the matrix to the picture (VF24-27), the turned one (VF08-11), its light (VF12-15) */
static void judge(R5900Ctx *c, const uint8_t *n, const uint8_t *shape, Found *r, Kept *keep, const Kind *in)      /* in: out_of_view() said 2, this is its kind */
{
    r->light = 0;
    if (in && tiny_px && tiny_kind(in, (const float *)(n + WORLD), shape)) { r->how = IS_TINY; return; }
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
        if (tiny_px && tiny(&vf[24], shape)) { r->how = IS_TINY; return; }
    }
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
static int put(R5900Ctx *c, uint32_t a, uint8_t *n, const Found *r, const Kept *keep)      /* 0: ask the original (the first part of an object also opens the packet) */
{
    HLE_FID_SCOPE(9);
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
    judge(c, n, shape, &r, &keep, o ? k : NULL);
    return put(c, a, n, &r, &keep);
}

/* Going from part to part waits for the memory each time: where the next one is stands in this one. The city's tree is the same every frame,
 * and all its parts have their matrix, so the order of the last walk is kept. It is only a guess: every link is looked at again, many at
 * once, before it is used. A second large object may be walked in the same frame, so a few trees are kept. A new one is written down in the
 * spare place, which only becomes a kept one if the tree is worth it: one that is not leaves the others alone. */
enum { DEEP = 8192, KEEP = 4096, WORTH = 64, TREES = 4 };
static struct Seen { uint32_t part, next, child, shape; } trees[TREES][KEEP], *seen = trees[0];      /* seen: the one in use */
static struct { uint32_t first, n, used, kinds, full; } tree[TREES];  /* n 0: nothing kept; full: with something to draw; kinds 0: neither is known yet */
enum { KINDS = 64 };                                     /* the last one: any other */
static uint8_t kind_at[TREES][KEEP];
static uint32_t nseen, spare, walks;
static int plain;                                        /* so far every part of this walk had its matrix and was not hidden */
static uint16_t order[TREES][KEEP];                      /* the parts with something to draw, then the others */
static Kind last;                                        /* of the part before: many have the same */
/* The parts of a kept tree are judged in bunches by the game's core and, if it can be had, the fourth one, each taking the next bunch that nobody has. The
 * system may take the fourth core away in the middle of one for milliseconds: nobody waits for it, a bunch that is not done when its turn comes is judged once
 * more. It writes to nothing but its own Exec. */
enum { BUNCH = 24, LINKS = 96, FREE = 0, TAKEN = 1, DONE = 2 };      /* parts to judge, others whose links are looked at; DONE + who */
typedef struct { R5900Ctx c; Kind kind[KINDS]; Found found[KEEP]; Kept kept[KEEP]; uint32_t nkept, bad; } Exec;
static Exec *execs;                                      /* 0: the game's core, 1: its mate */
static struct { const struct Seen *seen; const uint8_t *of; const uint16_t *order; uint32_t n, all, kinds, next, first, end; uint8_t state[KEEP / BUNCH + KEEP / LINKS + 2]; } job;      /* bunches first..end-1 are links */
static int mate_busy;
static void bunch(Exec *x, uint32_t b)
{
    const uint32_t n = job.n, end = (b + 1) * BUNCH < n ? (b + 1) * BUNCH : n;
    const uint16_t *const full = job.order;
#define LINKED(p, s) ((w(p, NEXT) ^ (s)->next) | (w(p, CHILD) ^ (s)->child) | (w(p, SHAPE) ^ (s)->shape) | ((h(p, FLAGS) & (HIDDEN | HAS_WORLD)) ^ HAS_WORLD))
    if (b >= job.first) {
        uint32_t bad = 0, i = n + (b - job.first) * LINKS;
        const uint32_t to = i + LINKS < job.all ? i + LINKS : job.all;
        for (; i < to; i++) {
            if (i + 8 < job.all) { const struct Seen *s = &job.seen[full[i + 8]]; const uint8_t *p = at(s->part); __builtin_prefetch(p + CHILD); __builtin_prefetch(p + FLAGS); __builtin_prefetch(at(s->shape) + STRIPS); }
            const struct Seen *s = &job.seen[full[i]];
            bad |= LINKED(at(s->part), s) | h(at(s->shape), STRIPS);
        }
        if (bad) x->bad = 1;
        return;
    }
    for (uint32_t i = b * BUNCH; i < end; i++) {
        if (i + 4 < n) { const struct Seen *s = &job.seen[full[i + 4]]; const uint8_t *p = at(s->part); __builtin_prefetch(p + WORLD); __builtin_prefetch(p + WORLD + 32); __builtin_prefetch(p + CHILD); __builtin_prefetch(p + FLAGS); __builtin_prefetch(at(s->shape) + BOX); __builtin_prefetch(at(s->shape) + STRIPS); }
        const struct Seen *s = &job.seen[full[i]];
        const uint8_t *p = at(s->part), *shape = at(s->shape);
        if (LINKED(p, s) || !h(shape, STRIPS)) { x->bad = 1; return; }
        Found *r = &x->found[i];
        r->how = IS_OUT;
        Kind *k = &x->kind[job.of[full[i]]];
        const int o = out_of_view(p, (const float *)(p + WORLD), shape, k, 0, r);
        if (o == 1) continue;
        r->more = x->nkept;
        judge(&x->c, p, shape, r, &x->kept[x->nkept], o ? k : NULL);
        if (r->how == IS_DRAWN) x->nkept++;
    }
}
static void ready(Exec *x, const R5900Ctx *c)
{
    x->c.ram = c->ram; x->c.ram_mask = c->ram_mask; x->c.fcr31 = c->fcr31; x->c.vu0 = c->vu0; x->nkept = x->bad = 0;
    for (uint32_t i = 0; i < job.kinds; i++) unused(&x->kind[i]);
    unused(&x->kind[KINDS - 1]);
}
static void take(int who, uint32_t most)
{
    Exec *x = &execs[who];
    for (uint32_t b; most-- && (b = __atomic_fetch_add(&job.next, 1, __ATOMIC_ACQ_REL)) < job.end;) {
        job.state[b] = TAKEN;
        bunch(x, b);
        __atomic_store_n(&job.state[b], (uint8_t)(DONE + who), __ATOMIC_RELEASE);
    }
}
static void mate(void) { take(1, ~0u); __atomic_store_n(&mate_busy, 0, __ATOMIC_RELEASE); }
int zoe_mate_run(void (*fn)(void)) __attribute__((weak));      /* the Vita's: starts it on core 3; 0: there is none */

static int again(R5900Ctx *c, uint32_t first, const uint8_t *now)
{
    uint32_t t = 0, n = 0, bad = 0;
    while (t < TREES && !(tree[t].n && tree[t].first == first)) t++;
    if (t == TREES) return 0;
    seen = trees[t]; nseen = tree[t].n; tree[t].used = walks;
    if (__atomic_load_n(&mate_busy, __ATOMIC_ACQUIRE)) return -1;      /* still with the walk before; what it reads has to stay */
    uint8_t *of = kind_at[t];
    uint16_t *const full = order[t];
    if (!tree[t].kinds) {
        const uint8_t *has[KINDS];
        uint32_t m = 0, q;
        for (uint32_t i = 0; i < nseen; i++) if (h(at(seen[i].shape), STRIPS)) full[n++] = (uint16_t)i;
        tree[t].full = n;
        for (uint32_t i = 0; i < nseen; i++) if (!h(at(seen[i].shape), STRIPS)) full[n++] = (uint16_t)i;
        for (uint32_t i = 0; i < tree[t].full; i++) {
            const uint8_t *p = at(seen[full[i]].part) + WORLD;
            for (q = 0; q < m && memcmp(has[q], p, 48); q++) {}
            if (q == m && m < KINDS - 1) has[m++] = p;
            of[full[i]] = (uint8_t)q;                    /* KINDS - 1 if there was no room */
        }
        tree[t].kinds = m + 1;
    }
    if (!execs && !(execs = calloc(2, sizeof *execs))) rt_fatal(c, "zoe_parts: no memory", first, n);
    n = tree[t].full;
    job.seen = seen; job.of = of; job.order = full; job.n = n; job.all = nseen; job.kinds = tree[t].kinds; job.next = 0;
    job.first = (n + BUNCH - 1) / BUNCH; job.end = job.first + (nseen - n + LINKS - 1) / LINKS;
    memset(job.state, FREE, job.end);
    tiny_pass();
    ready(&execs[0], c);
    if (with_mate && job.end >= 4) {
        ready(&execs[1], c);
        mate_busy = 1;
        __sync_synchronize();
        if (!zoe_mate_run) { take(1, job.end / 2); mate_busy = 0; }      /* the PC's: half of them the mate's way */
        else if (!zoe_mate_run(mate)) mate_busy = 0;
    }
    take(0, ~0u);
    uint8_t who[sizeof job.state];
    for (uint32_t b = 0; b < job.end; b++) {
        who[b] = __atomic_load_n(&job.state[b], __ATOMIC_ACQUIRE);
        if (who[b] < DONE) { bunch(&execs[0], b); who[b] = DONE; }
        bad |= execs[who[b] - DONE].bad;
    }
    if (bad) { tree[t].n = 0; return 0; }
    for (uint32_t i = 0; i < n; i++) {
        if (i + 6 < n) __builtin_prefetch(at(seen[full[i + 6]].part) + FLAGS);
        const struct Seen *s = &seen[full[i]];
        const Exec *x = &execs[who[i / BUNCH] - DONE];
        const Found *r = &x->found[i];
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
        if (!whole || (!empty && !one(c, a, n, shape, &last, 1))) original(c, a, n, now);
        if (child) walk(c, child, n + WORLD, k);
    }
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
    const int kept = again(c, first, (const uint8_t *)now);      /* 1: done; 0: another tree; -1: not now */
    if (kept <= 0) {
        nseen = 0; plain = !kept; unused(&last); tiny_pass();
        if (!kept) seen = trees[spare];
        walk(c, first, (const uint8_t *)now, 0);
        if (plain && nseen >= WORTH) {
            tree[spare].first = first; tree[spare].n = nseen; tree[spare].used = walks; tree[spare].kinds = 0;
            for (uint32_t t = 0; t < TREES; t++) if (!tree[t].n) { spare = t; break; } else if (tree[t].used < tree[spare].used) spare = t;
            tree[spare].n = 0;
        }
    }
    memcpy(&c->vu0.vf[28], now, 64);
}
