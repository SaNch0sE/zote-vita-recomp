/* zoe_limbs.c - what moves in joints, the robots above all: a tree of parts, each with its matrix from the one above it, drawn with up to four lights.
 *
 * The original goes through the tree with some fifteen small functions for each part, most of which move a few registers. This is the same in one: the VU0
 * program's own routines, the parts' own additions and the order of it all are as they were, so every number is too. */
#include "hle.h"
#include "r5900_rt.h"
#include "zoe_mat.h"
#include "zoe.h"

void HLE_CALL(zoeSprFlush)(R5900Ctx *c);
void HLE_CALL(zoeSprBuffer)(R5900Ctx *c);
int zoe_vu0(R5900Ctx *c, uint32_t addr);
void zoe_times(R5900Ctx *c, const uint8_t *m);           /* zoe_mat.c */

static inline uint8_t *at(uint32_t a) { return a >> 28 == 7 ? hle_spr + (a & 0x3FFF) : hle_ram + (a & (HLE_RAM_SIZE - 1)); }
static inline uint32_t w(const uint8_t *p, int o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
static inline uint32_t h(const uint8_t *p, int o) { uint16_t v; memcpy(&v, p + o, 2); return v; }
static inline void pw(uint8_t *p, int o, uint32_t v) { memcpy(p + o, &v, 4); }

enum { WORLD = 64, MIDDLE = 128, CHILD = 148, NEXT = 152, DEPTH = 156, FLAGS = 160, RESULT = 162, SHAPE = 164, ALTERED = 168, AFTER = 176 };      /* of a part */
enum { BOX = 64, STRIPS = 96, DRAWING = 104 };           /* of its shape */
enum { SORTED = 1, HIDDEN = 2, HAS_WORLD = 0x80, BENDS = 0x200 };
#define OPEN 0x004DBB08u
#define HEAD 0x004DBB0Cu
#define PACKET 0x004DBB10u
#define CAMERA 0x004DBB14u
#define PROGRAMS 0x004A7920u
#define DARK 0x004A7A90u                                 /* the light that is everywhere */
#define LIGHTS_NOW 0x004A7AACu                           /* three */
#define MIST 0x004A7A84u

static void call(R5900Ctx *c, uint32_t object, uint32_t table, int which, uint32_t a1, uint32_t a2)      /* a part's own function */
{
    const uint8_t *t = at(table);
    c->r[4].d[0] = SX32(object + (uint32_t)(int32_t)(int16_t)h(t, which)); c->r[5].d[0] = SX32(a1); c->r[6].d[0] = SX32(a2);
    rc_dispatch(c, w(t, which + 4));
}
static void open_packet(R5900Ctx *c)
{
    c->r[4].d[0] = c->r[5].d[0] = c->r[6].d[0] = 0;
    rc_dispatch(c, 0x0044EC50u);
    HLE_CALL(zoeSprBuffer)(c);
    const uint32_t to = (uint32_t)c->r[2].d[0], mist = gw(MIST);
    uint8_t *o = at(to), *cam = at(gw(CAMERA));
    sw_(HEAD, to);
    pw(o, 0, 0x10000005u); pw(o, 8, 0x01000101u); pw(o, 12, 0x6C050009u);
    memcpy(o + 16, cam + 64, 64);
    if (mist) memcpy(o + 80, at(mist) + 16, 16);
    else { pw(o, 80, 0); pw(o, 84, 0); pw(o, 88, 0); pw(o, 92, 0x43000000u); }
    pw(o, 92, w(cam, 304));
    c->r[4].d[0] = 6;
    HLE_CALL(zoeSprFlush)(c);
    sw_(PACKET, (uint32_t)c->r[2].d[0]);
}
static void lights(R5900Ctx *c, uint8_t *cam, const uint8_t *mid, uint32_t sp)      /* 00454880: colours and ways of three lights, by colour channel in VF12-15 */
{
    R5900Reg128 *const vf = c->vu0.vf;
    memcpy(cam, at(DARK), 12);
    memcpy(&vf[12], mid, 16);
    for (int i = 0; i < 3; i++) {
        uint8_t *to = cam + 16 + 16 * i;
        const uint32_t l = gw(LIGHTS_NOW + 4 * (uint32_t)i);
        if (!l) { memset(to, 0, 12); continue; }
        memcpy(&vf[13], at(l), 16);
        memcpy(at(sp - 16), at(l) + 32, 12); memcpy(&vf[14], at(sp - 16), 16);
        zoe_vu0(c, 0xBE0);
        memcpy(to, &vf[15], 16);
    }
    zoe_ran(c, 2, 0x004548C0u);
    uint32_t m[4][4];
    memcpy(m, cam, 64);
    for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) vf[12 + i].w[k] = m[k][i];
}
/* 00487220: a number without its fraction; 0 if it is below 0. What it leaves on the stack is left there as well: the game copies such a word into its heap now
 * and then, and as long as all of the memory is the same, a comparison finds every real mistake */
static uint32_t whole(R5900Ctx *c, uint32_t x, uint32_t sp)
{
    const uint32_t e = x >> 23 & 255;
    if (e < 127 + 31 && (e || !(x & 0x7FFFFF))) {
        uint8_t *left = at(sp - 48);
        pw(left, 16, x); pw(left, 0, e ? 3 : 2); pw(left, 4, x >> 31);
        if (e) { pw(left, 8, e - 127); pw(left, 12, (x & 0x7FFFFF) << 7 | 0x40000000u); }
        if (e && e < 127 && !(x >> 31)) zoe_ran(c, 1, 0x00487250u);
        return x >> 31 || e < 127 ? 0 : (uint32_t)u2f(x);
    }
    c->fpr[12].u = x;
    rc_dispatch(c, 0x00487220u);
    return (uint32_t)c->r[2].d[0];
}
static uint32_t in_view(R5900Ctx *c, uint8_t *n)         /* 00456040: 0 all of it, 1 some, 2 nothing */
{
    const uint8_t *box = at(w(n, SHAPE)) + BOX;
    R5900Reg128 *const vf = c->vu0.vf;
    zoe_vu0(c, 0x990);
    memcpy(&vf[1], hle_spr + 0x100, 16);
    memcpy(&vf[4], box, 12); vf[4].w[3] = 0;
    memcpy(&vf[5], box + 12, 12); vf[5].w[3] = 0;
    zoe_vu0(c, 0xA10);
    const uint32_t *vi = c->vu0.vi;
    memcpy(hle_spr + 0x80, &vf[6], 32);                  /* the scratchpad's start is also what CAMERA points at: draw() reads the middle there */
    for (int i = 0; i < 3; i++) pw(hle_spr, 0xA0 + 4 * i, fpu_mul(fpu_add(w(box, 4 * i), w(box, 12 + 4 * i)), 0x3F000000u));
    if (h(n, FLAGS) & SORTED) pw(n, DEPTH, fpu_cvt_w(fpu_add(vf[6].w[3], vf[7].w[3])));
    if (!(vi[2] | vi[3] | vi[18])) return 0;
    zoe_ran(c, 3, 0x004560B0u);
    uint32_t all = vi[2] & vi[3] & (vi[18] >> 12) & vi[18] & 0xFFF;
    return all & all >> 6 & 63 ? 2 : 1;
}
static void draw(R5900Ctx *c, uint32_t a, uint8_t *n, uint32_t sp)
{
    R5900Reg128 *const vf = c->vu0.vf;
    memcpy(&vf[4], at(gw(CAMERA)) + 160, 16);            /* the middle of its box */
    zoe_vu0(c, 0x880);
    memcpy(n + MIDDLE, &vf[4], 16);
    if (!gw(OPEN)) open_packet(c);
    uint8_t *o = at(gw(PACKET)), *cam = at(gw(CAMERA));
    const uint32_t open = gw(OPEN);
    if ((int32_t)open < 2) {
        sw_(OPEN, open + 1);
        pw(o, 0, 0x10000009u); pw(o, 8, 0x01000101u); pw(o, 12, 0x6C090000u);
    }
    pw(o, 28, h(n, FLAGS));
    if (h(n, RESULT) == 1) pw(o, 16, gw(PROGRAMS + 4));
    else { zoe_vu0(c, 0x910); pw(o, 16, gw(PROGRAMS)); }
    memcpy(o + 32, &vf[24], 64);
    memcpy(&vf[4], n + MIDDLE, 16);
    zoe_vu0(c, 0x8A0);
    lights(c, cam, n + MIDDLE, sp);
    memcpy(cam + 160, &vf[4], 16);
    zoe_vu0(c, 0xC50);
    uint32_t near = fpu_add(w(cam, 280), fpu_mul(w(cam, 284), w(cam, 172)));
    if (F(near) < F(w(cam, 272))) near = w(cam, 272);
    if (F(w(cam, 276)) < F(near)) near = w(cam, 276);
    pw(o, 152, near); pw(o, 156, whole(c, near, sp) << 4);
    memcpy(o + 96, &vf[12], 48);
    uint32_t to = gw(PACKET) + 160, used = 0;
    if (h(n, FLAGS) & BENDS) {                           /* the matrices of up to four parts it is stretched over */
        c->r[4].d[0] = SX32(a); c->r[5].d[0] = SX32(to);
        rc_dispatch(c, 0x0044FDB0u);
        used = (uint32_t)c->r[2].d[0]; to += used << 4;
    }
    uint32_t obj = w(n, ALTERED);
    if (obj) {
        c->r[7].d[0] = SX32(obj);
        call(c, obj, w(at(obj), 4), 16, to, a);
        const uint32_t q = (uint32_t)c->r[2].d[0];
        to += q << 4; used += q;
        obj = w(n, ALTERED);
        c->r[7].d[0] = SX32(w(at(obj), 4)); c->r[8].d[0] = SX32(obj);
        call(c, obj, w(at(obj), 4), 8, gw(PACKET) + 16, a);
    }
    uint8_t *e = at(to);
    pw(e, 0, 0x50000000u); pw(e, 4, w(at(w(n, SHAPE)), DRAWING)); pw(e, 8, 0x14000015u); pw(e, 12, 0x14000000u);
    used++;
    const uint32_t after = w(n, AFTER);
    if (after) {
        c->r[4].d[0] = SX32(w(n, AFTER + 4)); c->r[5].d[0] = SX32(a); c->r[6].d[0] = SX32(to + 16);
        rc_dispatch(c, after);
        used += (uint32_t)c->r[2].d[0];
    }
    c->r[4].d[0] = SX32(used + 10);
    HLE_CALL(zoeSprFlush)(c);
    sw_(PACKET, (uint32_t)c->r[2].d[0]);
}
static void limb(R5900Ctx *c, uint32_t a, uint32_t sp)   /* 0044ff20; sp: where its stack is in the original, for what it calls */
{
    uint8_t *n = at(a);
    R5900Reg128 *const vf = c->vu0.vf;
    if (w(n, NEXT)) limb(c, w(n, NEXT), sp - 128);
    const uint32_t flags = h(n, FLAGS);
    if (flags & HIDDEN) return;
    c->r[29].w[0] = sp;
    zoe_vu0(c, 0x8C0);                                   /* keep the matrix of the one above */
    if (flags & HAS_WORLD) memcpy(&vf[28], n + WORLD, 64);
    else { memcpy(&vf[4], n, 64); zoe_times(c, n); }
    const uint32_t obj = w(n, ALTERED);
    if (obj) call(c, obj, w(at(obj), 4), 24, a, obj);
    const uint32_t result = in_view(c, n);
    n[RESULT] = (uint8_t)result; n[RESULT + 1] = 0;
    if (h(at(w(n, SHAPE)), STRIPS) && result != 2) draw(c, a, n, sp);
    memcpy(n + WORLD, &vf[28], 64);
    if (w(n, CHILD)) limb(c, w(n, CHILD), sp - 128);
    zoe_vu0(c, 0x8E0);
}
HLE_FN(zoeLimbs)
{
    HLE_FID_SCOPE(15);
    const uint32_t sp = c->r[29].w[0];
    limb(c, (uint32_t)c->r[4].d[0], sp - 128);
    c->r[29].w[0] = sp;
}
