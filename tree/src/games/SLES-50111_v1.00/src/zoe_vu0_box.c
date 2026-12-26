/* zoe_vu0_box.c - two routines of the game's VU0 program, written natively: is a box in view? (pack.toml, native)
 *
 * Called about 660 times a frame for all things that may be drawn. VF04 and VF05 are two opposite corners, VF24-VF27 the
 * matrix. The program multiplies all eight corners out one by one; here sums that several corners share are made once: 24
 * products and 80 sums, not 128 of each. Each is rounded as before, and every register ends as the program leaves it, but
 * for the MAC flags, which nothing reads. No operand has exponent 255 (the caller checks: micro_gen.py, lever guard). */
#include "r5900_rt.h"

typedef float f32a __attribute__((may_alias));
#define F(r) ((f32a *)(void *)(r).w)

/* clip8: what CLIP finds for corners p[0]-p[3] and p[4]-p[7], six bits each, the first one highest */
#ifdef __ARM_NEON
#include <arm_neon.h>
static inline void clip8(const R5900Reg128 *p, uint32_t out[2])
{
    static const uint32_t bits[4] = {1, 4, 16, 0};     /* above; one place higher: below */
    const uint32x4_t pos = vld1q_u32(bits), top = vdupq_n_u32(0x007FFFFF);
    uint32x4_t r[2];
#pragma GCC unroll 8
    for (int k = 0; k < 8; k++) {
        uint32x4_t v = vld1q_u32(p[k].w), a = vreinterpretq_u32_f32(vabsq_f32(vreinterpretq_f32_u32(v)));
        /* the limit is |w|; of a w with exponent 0, the largest such number */
        uint32x4_t w = vdupq_lane_u32(vget_high_u32(a), 1);
        uint32x4_t is = vcgtq_u32(a, vmaxq_u32(w, top));
        uint32x4_t bit = vandq_u32(is, vshlq_u32(pos, vreinterpretq_s32_u32(vshrq_n_u32(v, 31))));
        r[k / 4] = k % 4 ? vorrq_u32(vshlq_n_u32(r[k / 4], 6), bit) : bit;
    }
    uint32x2_t x = vorr_u32(vget_low_u32(r[0]), vget_high_u32(r[0])), y = vorr_u32(vget_low_u32(r[1]), vget_high_u32(r[1]));
    vst1_u32(out, vpadd_u32(x, y));                    /* no bit is in both halves */
}
/* Copies and comparisons do not round, so NEON gives the same bits; no value here is a denormal */
static inline void copy(R5900Reg128 *to, const R5900Reg128 *from) { vst1q_u32(to->w, vld1q_u32(from->w)); }
static inline float not_below_0(float x) { return vget_lane_f32(vmax_f32(vdup_n_f32(x), vdup_n_f32(0)), 0); }
static inline float least_w(const R5900Reg128 *p, float w)
{
    float32x4_t m = vdupq_n_f32(w);
#pragma GCC unroll 8
    for (int k = 0; k < 8; k++) m = vminq_f32(m, vld1q_f32((const f32a *)(const void *)p[k].w));
    return vgetq_lane_f32(m, 3);
}
#else
static inline void clip8(const R5900Reg128 *p, uint32_t out[2])
{
    for (int k = 0; k < 8; k++) {
        uint32_t w = p[k].w[3] & 0x7FFFFFFFu, c = 0;
        if (w < 0x007FFFFFu) w = 0x007FFFFFu;
        for (int i = 0; i < 3; i++) if ((p[k].w[i] & 0x7FFFFFFFu) > w) c |= (p[k].w[i] >> 31 ? 2u : 1u) << (2 * i);
        out[k / 4] = (k % 4 ? out[k / 4] << 6 : 0) | c;
    }
}
static inline void copy(R5900Reg128 *to, const R5900Reg128 *from) { *to = *from; }
static inline float not_below_0(float x) { return x > 0 ? x : 0; }
static inline float least_w(const R5900Reg128 *p, float w)
{
    for (int k = 0; k < 8; k++) if (F(p[k])[3] < w) w = F(p[k])[3];
    return w;
}
#endif

static inline __attribute__((always_inline)) void box(R5900Ctx *c, int nearest)
{
    R5900Reg128 *const vf = c->vu0.vf;
    R5900Reg128 p[8];
    uint32_t *const vi = c->vu0.vi, clip[2];
    const float ax = F(vf[4])[0], ay = F(vf[4])[1], az = F(vf[4])[2], bx = F(vf[5])[0], by = F(vf[5])[1], bz = F(vf[5])[2];
    const float scale = F(vf[1])[0], base = F(vf[1])[1];
#pragma GCC unroll 4
    for (int i = 0; i < 4; i++) {
        const float m0 = F(vf[24])[i], m1 = F(vf[25])[i], m2 = F(vf[26])[i], m3 = F(vf[27])[i];
        const float x0 = m0 * ax, x1 = m0 * bx, y0 = m1 * ay, y1 = m1 * by, z0 = m2 * az, z1 = m2 * bz;
        const float s0 = x0 + y0, s1 = x1 + y0, s2 = x0 + y1, s3 = x1 + y1, last = s0 + z1;
        F(p[0])[i] = (s0 + z0) + m3;
        F(p[1])[i] = (s1 + z0) + m3;
        F(p[2])[i] = (s2 + z0) + m3;
        F(p[3])[i] = (s3 + z0) + m3;
        F(p[4])[i] = (s3 + z1) + m3;
        F(p[5])[i] = (s2 + z1) + m3;
        F(p[6])[i] = (s1 + z1) + m3;
        F(p[7])[i] = last + m3;
        F(c->vu0.acc)[i] = last;
    }
    clip8(p, clip);
    /* the depth of the first and the fifth corner, scaled, not below 0 */
    const float d0 = F(p[0])[3] * scale, d1 = F(p[4])[3] * scale;
    copy(&vf[6], &vf[7]);
    F(vf[6])[3] = not_below_0(d0 + base);
    F(vf[7])[3] = not_below_0(d1 + base);
    float w = d1;
    if (nearest) {                                     /* and of the nearest one; 1e20 is the program's start value */
        w = least_w(p, 1e20f) * scale;
        F(vf[3])[3] = not_below_0(w + base);
        vi[21] = 0;
    }
    F(c->vu0.acc)[3] = w;
#pragma GCC unroll 4
    for (int k = 0; k < 4; k++) copy(&vf[8 + k], &p[4 + k]);
    vi[2] = clip[0] >> 12;
    vi[3] = clip[0] & 0xFFF;
    vi[1] = clip[1] >> 12;
    vi[8] = 0;
    vi[18] = clip[1];
    vi[26] = nearest ? 0x17C : 0x15B;
}

void zoe_vu0_box(R5900Ctx *c) { box(c, 0); }
void zoe_vu0_box_nearest(R5900Ctx *c) { box(c, 1); }
