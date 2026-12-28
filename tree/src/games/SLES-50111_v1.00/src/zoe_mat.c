/* zoe_mat.c - three routines of the game's matrix library, written natively: a product, a part's place in the world, a loose piece;
 * the matrix in use times another, and the lights that reach a part.
 *
 * When a building comes down, each of its pieces is set up again in every frame. Translated, each VU0 instruction was a call and each number went
 * through memory. The same bits come out: the VU0's and the FPU's order of operations, rounded toward zero; whatever has an operand with exponent
 * 255 goes to the original. */
#include "hle.h"
#include "r5900_rt.h"
#include "zoe.h"
#include "zoe_mat.h"

void GUEST_FN(zoeMatMul)(R5900Ctx *c);
void GUEST_FN(zoeLoosePiece)(R5900Ctx *c);
void GUEST_FN(zoeLights)(R5900Ctx *c);
int zoe_vu0(R5900Ctx *c, uint32_t addr);

enum { OWN = 0, WORLD = 64, MIDDLE = 128, RADIUS = 140, PARENT = 144, FLAGS = 160, SHAPE = 164, TURNED = 184, PART = 192 };     /* of a part */
enum { HAS_WORLD = 0x80, LOOSE = 0x28, NOT_TURNED = 0x20 };
enum { BOX = 64 };                                       /* of a shape: two corners */

static inline uint8_t *at(uint32_t a) { return a >> 28 == 7 ? hle_spr + (a & 0x3FFF) : hle_ram + (a & (HLE_RAM_SIZE - 1)); }
static inline uint32_t w(const uint8_t *p, int o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
static inline uint16_t h(const uint8_t *p, int o) { uint16_t v; memcpy(&v, p + o, 2); return v; }
static inline float f(const uint8_t *p, int o) { return u2f(f_in(w(p, o))); }
static inline void pw(uint8_t *p, int o, uint32_t v) { memcpy(p + o, &v, 4); }
static inline void pf(uint8_t *p, int o, float v) { memcpy(p + o, &v, 4); }

HLE_FN(zoeMatMul)                                        /* a0 = a0 * a1 */
{
    HLE_FID_SCOPE(11);
    uint8_t *a = at((uint32_t)c->r[4].d[0]);
    const uint8_t *b = at((uint32_t)c->r[5].d[0]);
    if (!all_finite((const float *)a, 4) || !all_finite((const float *)b, 4)) { GUEST_FN(zoeMatMul)(c); return; }
    float m[4][4];
    product(m, a, b);
    memcpy(a, m, 64);
    memcpy(at((uint32_t)c->r[29].d[0] - 64), m, 64);     /* the original works on the stack, and callers copy what is left there as the fourth number of a vector */
}

void zoe_times(R5900Ctx *c, const uint8_t *m)            /* the matrix in use, VF28-31, times m */
{
    R5900Reg128 *const vf = c->vu0.vf;
    if (all_finite((const float *)vf[28].w, 4) && all_finite((const float *)m, 4)) {
        float r[4][4];
        product(r, &vf[28], m);
        memcpy(&vf[28], r, 64);
    } else {
        memcpy(&vf[4], m, 64);
        zoe_vu0(c, 0x800);
    }
}

HLE_FN(zoeTimes)
{
    HLE_FID_SCOPE(11);
    const uint8_t *m = at((uint32_t)c->r[4].d[0]);
    memcpy(&c->vu0.vf[4], m, 64);
    zoe_times(c, m);
}

/* Which lights reach this point? One that is set for all, then up to two of the first list and what is left of four of the second. */
#define LIGHT_ALL 0x004A7A44u
#define LIGHT_AT 0x004A7A90u
#define LIGHTS_1 0x004A7A04u
#define LIGHTS_2 0x004A79C4u
#define LIGHT_NOW 0x004A7AA8u                            /* four places */
HLE_FN(zoeLights)
{
    HLE_FID_SCOPE(13);
    const uint8_t *p = at((uint32_t)c->r[4].d[0]);
    const uint32_t all = gw(LIGHT_ALL);
    int fine = all_finite((const float *)p, 1);
    for (int k = 0; k < 2; k++) for (uint32_t l = gw(k ? LIGHTS_2 : LIGHTS_1); l && fine; l = w(at(l), 52)) fine = all_finite((const float *)at(l), 1) && all_finite((const float *)(at(l) + 32), 1);
    if (!fine) { GUEST_FN(zoeLights)(c); return; }
    sw_(LIGHT_NOW, all);
    for (int i = 0; i < 3; i++) sw_(LIGHT_AT + 4 * i, all ? w(at(all), 4 * i) : 0);
    if (all && at(all)[56] == 4) {                       /* a direction, which turns with the camera */
        const R5900Reg128 a0 = c->r[4], ra = c->r[31];
        sw_(LIGHT_AT + 12, 0);
        c->r[4].d[0] = c->r[6].d[0] = SX32(LIGHT_AT); c->r[5].d[0] = SX32(gw(0x70000138u));
        c->r[31].d[0] = SX32(0x00454378u);
        rc_dispatch(c, 0x0046B408u);
        c->r[4] = a0; c->r[31] = ra;
    }
    const float x = f(p, 0), y = f(p, 4), z = f(p, 8);
    float d[3] = {0, 0, 0};
    int n = 1, any = 0;
    uint32_t turns = 0;                                  /* of the original's loops, which are its time */
    for (int k = 0; k < 2; k++) {
        uint32_t did = 0;
        for (uint32_t l = gw(k ? LIGHTS_2 : LIGHTS_1); l && n < 3 + k; l = w(at(l), 52), did++) {
            const uint8_t *q = at(l);
            const float reach = f(q, 36);
            d[0] = x - f(q, 0); d[1] = y - f(q, 4); d[2] = z - f(q, 8); any = 1;
            if (!(__builtin_fabsf(d[0]) < reach) || !(__builtin_fabsf(d[1]) < reach) || !(__builtin_fabsf(d[2]) < reach)) continue;
            const float xx = d[0] * d[0], yy = d[1] * d[1], zz = d[2] * d[2], s = xx + yy;
            if (s + zz < f(q, 44)) sw_(LIGHT_NOW + 4 * n++, l);
        }
        if (did) turns += did - 1;
    }
    if (n < 4) turns += 3 - (uint32_t)n;
    for (; n < 4; n++) sw_(LIGHT_NOW + 4 * n, 0);
    if (any) {                                           /* what the original leaves below the stack, see zoeMatMul */
        uint8_t *o = at((uint32_t)c->r[29].d[0] - 80);
        for (int k = 0; k < 2; k++) { for (int i = 0; i < 3; i++) pf(o, 16 * k + 4 * i, d[i]); pw(o, 16 * k + 12, 0x3F800000u); }
    }
    zoe_ran(c, turns, 0x00454308u);
}

/* a part's matrix in the world becomes the one in use; worked out, from those above it, if it is not known yet */
static void world(R5900Ctx *c, uint8_t *n)
{
    R5900Reg128 *const vf = c->vu0.vf;
    uint32_t flags = h(n, FLAGS);
    if (flags & HAS_WORLD) { memcpy(&vf[28], n + WORLD, 64); return; }
    flags |= HAS_WORLD;
    memcpy(n + FLAGS, &flags, 2);
    uint32_t up = w(n, PARENT);
    if (up) world(c, at(up));
    else {                                               /* the first part: its object stands before it, and may hang on a part of another */
        up = w(n, -32);
        if (up) { world(c, at(up)); zoe_times(c, n - 160); memcpy(n - 96, &vf[28], 64); }
        else memcpy(&vf[28], n - 160, 64);
    }
    zoe_times(c, n + OWN);
    memcpy(n + WORLD, &vf[28], 64);
}
HLE_FN(zoePartWorld) { HLE_FID_SCOPE(12); world(c, at((uint32_t)c->r[4].d[0])); }

static void turned_round(uint8_t *o, const uint8_t *m)   /* the inverse of a matrix that only turns and moves */
{
    const float x = f(m, 48), y = f(m, 52), z = f(m, 56);
    uint32_t r[16];
    for (int i = 0; i < 3; i++) {
        for (int k = 0; k < 3; k++) r[4 * k + i] = w(m, 16 * i + 4 * k);
        r[4 * i + 3] = 0;
        const float xy = -f(m, 16 * i) * x + -f(m, 16 * i + 4) * y;
        r[12 + i] = f2u(xy + -f(m, 16 * i + 8) * z);
    }
    r[15] = 0x3F800000u;
    memcpy(o, r, 64);
}

HLE_FN(zoeLoosePiece)                                    /* its matrix, the ball round it, and its matrix the other way round */
{
    HLE_FID_SCOPE(12);
    uint8_t *n = at((uint32_t)c->r[4].d[0]);
    {   /* the pieces stand one behind the other and are done in that order. A line from the memory takes 350 ns, two pieces ahead 100; further ahead is slower */
        const uint8_t *p = at((uint32_t)c->r[4].d[0] + 2 * PART), *q = at((uint32_t)c->r[4].d[0] + PART);
        for (int i = 0; i < PART; i += 32) __builtin_prefetch(p + i);
        __builtin_prefetch(at(w(q, SHAPE)) + BOX);
        if (!(h(q, FLAGS) & NOT_TURNED)) { const uint8_t *t = at(w(q, TURNED)); __builtin_prefetch(t); __builtin_prefetch(t + 32); }
    }
    if (!(h(n, FLAGS) & LOOSE)) { GUEST_FN(zoeLoosePiece)(c); return; }
    world(c, n);
    const uint8_t *box = at(w(n, SHAPE)) + BOX, *m = n + WORLD;
    if (!all_finite((const float *)m, 4) || !all_finite((const float *)box, 1) || !all_finite((const float *)(box + 8), 1)) { GUEST_FN(zoeLoosePiece)(c); return; }
    const float ax = f(box, 0), ay = f(box, 4), az = f(box, 8), bx = f(box, 12), by = f(box, 16), bz = f(box, 20);
    const float x = (ax + bx) * 0.5f, y = (ay + by) * 0.5f, z = (az + bz) * 0.5f;
    for (int i = 0; i < 3; i++) {
        const float s = f(m, 4 * i) * x + f(m, 16 + 4 * i) * y;
        const float t = s + f(m, 32 + 4 * i) * z;
        pf(n, MIDDLE + 4 * i, t + f(m, 48 + 4 * i));
    }
    const float dx = ax - bx, dy = ay - by, dz = az - bz, xx = dx * dx, yy = dy * dy, zz = dz * dz;
    pw(n, RADIUS, fpu_mul(fpu_sqrt(f2u((xx + yy) + zz)), 0x3F000000u));
    if (!(h(n, FLAGS) & NOT_TURNED)) turned_round(at(w(n, TURNED)), m);
}
