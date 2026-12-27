/* zoe_mat.h - the product of two 4x4 matrices, rounded as the VU0 does (toward zero), and the test it needs: no operand with exponent 255 */
#pragma once
#include <string.h>
#include "r5900_rt.h"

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
#else
static inline void product(float (*out)[4], const void *mm, const void *vv)
{
    float m[4][4], v[4][4];
    memcpy(m, mm, 64); memcpy(v, vv, 64);
    for (int k = 0; k < 4; k++) for (int i = 0; i < 4; i++) {
        float s = m[0][i] * v[k][0];
        s = s + m[1][i] * v[k][1]; s = s + m[2][i] * v[k][2]; s = s + m[3][i] * v[k][3];
        out[k][i] = s;
    }
}
static inline uint32_t mat_word(const void *p, int o) { uint32_t v; memcpy(&v, (const uint8_t *)p + o, 4); return v; }
static inline int all_finite(const void *p, int n)
{
    for (int i = 0; i < 4 * n; i++) if (mat_word(p, 4 * i) << 1 >= 0xFF000000u) return 0;
    return 1;
}
#endif
