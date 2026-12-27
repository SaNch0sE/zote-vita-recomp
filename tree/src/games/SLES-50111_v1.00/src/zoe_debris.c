/* zoe_debris.c - pieces of explosions: flying triangles, spinning triangles, sparks.
 *
 * Up to 50 effects at once with some 1,500 pieces, a quarter of the game's time in the heaviest passes of the first level.
 * Each piece is on its own: speed plus last position, gravity, a turn. Translated, every number went through memory and each
 * turn built a 4x4 matrix that is mostly 0 and 1; here a piece stays in registers. The same bits come out: additions and
 * products in the original's order, inputs clamped as the EE does (exponent 255: the largest number), terms that are 0
 * left out where they cannot change even the sign of a 0. */
#include "hle.h"
#include "r5900_rt.h"
#include "zoe.h"

void fn_0045cc90(R5900Ctx *c);                           /* *a0 = matrix a1 * vector a2; leaves both in VF1-VF6 */

typedef struct { float x, y, z; } V3;
static inline uint8_t *at(uint32_t a) { return hle_ram + (a & (HLE_RAM_SIZE - 1)); }
static inline uint32_t w(const uint8_t *p, int o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
static inline uint16_t h(const uint8_t *p, int o) { uint16_t v; memcpy(&v, p + o, 2); return v; }
static inline float f(const uint8_t *p, int o) { return u2f(f_in(w(p, o))); }
static inline float raw(const uint8_t *p, int o) { float v; memcpy(&v, p + o, 4); return v; }
static inline void pf(uint8_t *p, int o, float v) { memcpy(p + o, &v, 4); }
static inline void put(uint8_t *p, V3 v) { pf(p, 0, v.x); pf(p, 4, v.y); pf(p, 8, v.z); }
static inline V3 add(V3 a, V3 b) { return (V3){a.x + b.x, a.y + b.y, a.z + b.z}; }
static inline V3 sub(V3 a, V3 b) { return (V3){a.x - b.x, a.y - b.y, a.z - b.z}; }

#ifdef __ARM_NEON
#include <arm_neon.h>
static inline float32x4_t clamped(const uint8_t *p)      /* integer work only: NEON would round its own way */
{
    uint32x4_t v = vld1q_u32((const uint32_t *)p), m = vminq_u32(vandq_u32(v, vdupq_n_u32(0x7FFFFFFFu)), vdupq_n_u32(F_FMAX));
    return vreinterpretq_f32_u32(vbslq_u32(vdupq_n_u32(0x80000000u), v, m));
}
static inline V3 get(const uint8_t *p)
{
    float32x4_t v = clamped(p);
    return (V3){vgetq_lane_f32(v, 0), vgetq_lane_f32(v, 1), vgetq_lane_f32(v, 2)};
}
#else
static inline V3 get(const uint8_t *p) { return (V3){f(p, 0), f(p, 4), f(p, 8)}; }
#endif

/* n loop turns, counted as the translated loop counts them (virtual time) */
void zoe_ran(R5900Ctx *c, uint32_t n, uint32_t where)
{
    hle_backedge_count += n;
    while (__builtin_expect(hle_backedge_count >= RC_BACKEDGE_PERIOD, 0)) {
        uint32_t over = hle_backedge_count - RC_BACKEDGE_PERIOD;
        hle_where = where;
        hle_backedge_slow(c);
        hle_backedge_count += over;
    }
}

/* the drawing data has two vertex buffers, one per frame: the one to fill, and the last frame's */
static void buffers(const uint8_t *model, uint8_t **now, const uint8_t **before)
{
    int8_t which = (int8_t)model[146];
    *now = at(w(model, which == 1 ? 152 : 148)) + 32;
    *before = at(w(model, which == 0 ? 152 : 148)) + 32;
}

static void aged(uint8_t *o, int age, int life)          /* one frame older; byte 3: this effect is over */
{
    uint16_t a = (uint16_t)(h(o, age) + 1);
    memcpy(o + age, &a, 2);
    if (a >= h(o, life)) o[3] = 1;
}

/* a triangle's corners follow the last frame's, unless this buffer's corner is already 1000 below the ground; returns
 * which ones moved */
#define DEEP 0xC47A0000u                                 /* -1000; as an integer, every number above it is smaller */
static inline unsigned fly(const uint8_t *now, const uint8_t *before, V3 v, float base, V3 *p)
{
    float y0 = raw(now, 4) + base, y1 = raw(now, 52) + base, y2 = raw(now, 100) + base;
    if (__builtin_expect(f2u(y0) < DEEP && f2u(y1) < DEEP && f2u(y2) < DEEP && w(now, 4) <= 0xFF800000u &&
                         w(now, 52) <= 0xFF800000u && w(now, 100) <= 0xFF800000u, 1)) {
        p[0] = add(get(before), v);
        p[1] = add(get(before + 48), v);
        p[2] = add(get(before + 96), v);
        return 7;
    }
    unsigned moved = 0;
    for (int k = 0; k < 3; k++) {
        V3 q = get(now + 48 * k);
        int moves = u2f(DEEP) < q.y + base;
        p[k] = moves ? add(get(before + 48 * k), v) : q;
        moved |= (unsigned)moves << k;
    }
    return moved;
}

HLE_FN(zoeDebris)
{
    uint8_t *o = at((uint32_t)c->r[4].d[0]), *now, *v = o + 14624;
    const uint8_t *before;
    uint32_t n = h(o, 15428);
    float base = f(o, 20), gravity = f(o, 15424);
    buffers(o + 48, &now, &before);
    for (uint32_t i = 0; i < n; i++, v += 16, now += 144, before += 144) {
        V3 speed = get(v), p[3];
        unsigned moved = fly(now, before, speed, base, p);
        for (int k = 0; k < 3; k++) if (moved >> k & 1) put(now + 48 * k, p[k]);
        pf(v, 4, speed.y - gravity);
    }
    if (n) zoe_ran(c, 3 * n - 1, 0x004328A8u);
    aged(o, 32, 34);
}

/* each triangle also turns about its middle, by one of 15 matrices */
HLE_FN(zoeDebrisSpin)
{
    uint32_t obj = (uint32_t)c->r[4].d[0], n, matrix = 0;
    uint8_t *o = at(obj), *now, *v = o + 29024;
    const uint8_t *before, *turn = o + 31584;
    float base = f(o, 20), gravity = f(o, 31784);
    V3 d = {0, 0, 0};
    n = h(o, 31788);
    buffers(o + 48, &now, &before);
    for (uint32_t i = 0; i < n; i++, v += 16, now += 144, before += 144) {
        V3 speed = get(v), p[3];
        fly(now, before, speed, base, p);
        float third = 3.0f;
        V3 mid = {(0.0f + p[0].x + p[1].x + p[2].x) / third, (0.0f + p[0].y + p[1].y + p[2].y) / third,
                  (0.0f + p[0].z + p[1].z + p[2].z) / third};
        V3 a = sub(p[0], mid), b = sub(p[1], mid);
        d = sub(p[2], mid);
        matrix = obj + 30624 + 64 * h(turn, 2 * i);
        const uint8_t *m = at(matrix);
        V3 r = get(m), A, B, D;                          /* the three corners side by side: a VMLA's sum takes 8 cycles */
#define ROW(op, k) \
        A.x op r.x * a.k; A.y op r.y * a.k; A.z op r.z * a.k; \
        B.x op r.x * b.k; B.y op r.y * b.k; B.z op r.z * b.k; \
        D.x op r.x * d.k; D.y op r.y * d.k; D.z op r.z * d.k;
        ROW(=, x)
        r = get(m + 16);
        ROW(+=, y)
        r = get(m + 32);
        ROW(+=, z)
#undef ROW
        r = get(m + 48);                                 /* times 1 */
        put(now, add(mid, add(A, r)));
        put(now + 48, add(mid, add(B, r)));
        put(now + 96, add(mid, add(D, r)));
        pf(v, 4, speed.y - gravity);
    }
    if (n) {                                             /* the last product once more, for what it leaves in the VU0 */
        uint32_t sp = (uint32_t)c->r[29].d[0] - 240;
        uint8_t *s = at(sp);
        put(s + 16, d);
        pf(s, 28, 1.0f);
        c->r[4].d[0] = sp + 32;
        c->r[5].d[0] = matrix;
        c->r[6].d[0] = sp + 16;
        fn_0045cc90(c);
        zoe_ran(c, 5 * n - 1, 0x00433FF8u);
    }
    aged(o, 32, 34);
}

static inline float over(float a, float b)               /* DIV.S of clamped numbers: by 0 it gives the largest */
{
    return __builtin_expect((f2u(b) & 0x7F800000u) == 0, 0) ? u2f(((f2u(a) ^ f2u(b)) & 0x80000000u) | F_FMAX) : a / b;
}

/* a spark is a streak: a triangle from its place to 4.5 times its speed ahead, wider with speed */
HLE_FN(zoeSparks)
{
    uint8_t *o = at((uint32_t)c->r[4].d[0]), *now, *v = o + 14592;
    const uint8_t *before;
    uint32_t n = h(o, 15416);
    int fading = h(o, 15408) >> 1 < h(o, 15410);
    float fade = f(o, 15412), cx = 0, cz = 0;
    V3 q = {0, 0, 0};
    buffers(o + 16, &now, &before);
    for (uint32_t i = 0; i < n; i++, v += 16, now += 144, before += 144) {
        V3 s = get(v), p = add(get(before), s);
        float xx = s.x * s.x, yy = s.y * s.y, zz = s.z * s.z;
        float flat = __builtin_sqrtf(xx + zz), len = __builtin_sqrtf(xx + yy + zz);
        float wide = len / 15.0f, up = over(s.y, len), along = over(flat, len), ahead = len * 4.5f;
        wide = wide < 1.0f ? 1.0f : 16.0f < wide ? 16.0f : wide;
        cx = over(s.x, flat);
        cz = over(s.z, flat);
        /* turned up or down, then round: (ahead, +-wide, 0) */
        float ax = along * ahead, ay = up * ahead, bx = up * wide, by = along * wide;
        float qx = ax - bx, qy = ay + by;
        q = (V3){ax + bx, ay - by, 0.0f};
        V3 l = {cx * qx + 0.0f, qy + 0.0f, cz * qx + 0.0f}, r = {cx * q.x + 0.0f, q.y + 0.0f, cz * q.x + 0.0f};
        put(now, p);
        put(now + 48, add(p, l));
        put(now + 96, add(p, r));
        if (fading)
            for (int k = 0; k < 3; k++) pf(now, 48 * k - 4, f(before, 48 * k - 4) - fade);
        pf(v, 4, s.y - u2f(0x3ECCCCCDu));
    }
    if (n) {
        uint32_t sp = (uint32_t)c->r[29].d[0] - 384;
        uint8_t *s = at(sp);
        const float m[16] = {cx, 0, cz, 0, 0, 1, 0, 0, -cz, 0, cx, 0, 0, 0, 0, 1};
        memcpy(s + 96, m, 64);
        put(s + 80, (V3){q.x + 0.0f, q.y + 0.0f, 0.0f});
        pf(s, 92, 1.0f);
        c->r[4].d[0] = sp + 160;
        c->r[5].d[0] = sp + 96;
        c->r[6].d[0] = sp + 80;
        fn_0045cc90(c);
        zoe_ran(c, n - 1, 0x004331D0u);
    }
    aged(o, 15410, 15408);
}
