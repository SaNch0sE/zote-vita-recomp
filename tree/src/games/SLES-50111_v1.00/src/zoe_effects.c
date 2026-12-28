/* zoe_effects.c - fire, smoke, dust: a list of single sprites, each with a matrix of its own, turned to the eye.
 *
 * Up to 870 a pass when a building comes down. The original goes through some ten small functions for each, keeps the matrix in use on the VU0's stack, and fills
 * in a packet of 336 bytes, of which all but 68 are as in the one before.
 *
 * So if such a packet follows one that differs in nothing else, only its short form is written: 96 bytes at the place where all of it would be, with a tag of its own.
 * zoe_draw.c takes it as it is, or fills in the rest from the one before. Only once that has asked for a list: for all else (the tests without a picture) packets are whole. */
#include "hle.h"
#include "r5900_rt.h"
#include "zoe_mat.h"
#include "zoe.h"

void GUEST_FN(zoeParticle)(R5900Ctx *c);
void HLE_CALL(zoeParticle)(R5900Ctx *c);
void HLE_CALL(zoeMaterial)(R5900Ctx *c);                 /* zoe_packet.c */
int zoe_vu0(R5900Ctx *c, uint32_t addr);
void zoe_times(R5900Ctx *c, const uint8_t *m);           /* zoe_mat.c */

static inline uint8_t *at(uint32_t a) { return a >> 28 == 7 ? hle_spr + (a & 0x3FFF) : hle_ram + (a & (HLE_RAM_SIZE - 1)); }
static inline uint32_t w(const uint8_t *p, int o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
static inline uint16_t h(const uint8_t *p, int o) { uint16_t v; memcpy(&v, p + o, 2); return v; }
static inline void pw(uint8_t *p, int o, uint32_t v) { memcpy(p + o, &v, 4); }

#define PARTICLE 0x0045A7D8u
#define DRAW_BY_TYPE 0x004AA718u                         /* functions, by the first byte of a thing in the list */
#define STILL 0x004AAD4Cu                                /* 1: what has two sets of corners keeps to one */
enum { NEXT = 12, OWN = 32, COLOUR = 120, TEXTURES = 124, PRIM = 128, TEXTURE = 136, COUNT = 140, KIND = 144, SIDE = 146, FRESH = 147, CORNERS = 148, MORE = 164 };
int zoe_short_sprites;                                   /* 1: somebody reads them */

static struct { uint32_t to, flags_kind, colour, textures, prim, alpha, texture, count; } before;      /* the packet before; to 0: there is none */

static void particle(R5900Ctx *c, uint32_t a, uint32_t kind)
{
    HLE_FID_SCOPE(14);
    uint8_t *m = at(a);
    R5900Reg128 *const vf = c->vu0.vf;
    if (!w(m, COUNT)) return;
    if (!all_finite(vf[28].w, 4)) { before.to = 0; c->r[4].d[0] = SX32(a); c->r[5].d[0] = kind; GUEST_FN(zoeParticle)(c); return; }
    pw(m, KIND, (kind & 0xFFFF) | (uint32_t)m[SIDE] << 16 | 2u << 24);
    if (!gb(STILL) && !(m[SIDE] & 0x80)) { m[FRESH] = 1; m[SIDE] = (uint8_t)(1 - m[SIDE]); }
    const uint32_t flags = h(m, 2), prim = w(m, PRIM);
    if ((prim & 7) == 6 && !(flags & 0x84)) {            /* turned to the eye */
        const uint8_t *eye = at(w(hle_spr, 312));
        memcpy(m + OWN + 16, eye + 16, 12); memcpy(m + OWN, eye, 12);
    }
    if (flags & 0x400) memcpy(&vf[28], m + OWN, 64);
    else {
        if (!(flags & 0x4000)) {
            vf[31].w[1] = f2u(u2f(vf[31].w[1]) * u2f(0x3F5FFFFFu));
            memcpy(at((uint32_t)c->r[29].d[0] - 112), &vf[28], 64);     /* the original's stack */
        }
        memcpy(&vf[4], m + OWN, 64);
        zoe_times(c, m + OWN);
    }
    const uint32_t to = gw(HLE_SYM_packet_end), same = flags | kind << 16;
    if (zoe_short_sprites && before.to && before.to + ZOE_SPRITE == to && before.flags_kind == same && before.prim == prim && before.count == w(m, COUNT) && before.texture == w(m, TEXTURE)
        && before.textures == w(m, TEXTURES) && before.colour == w(m, COLOUR) && before.alpha == w(m, PRIM + 4) && !h(m, MORE)) {
        if (!hle_in_intr) hle_safe_point(c, 50);         /* zoe_spr.c's */
        uint8_t *o = at(to);
        const uint32_t i = gw(HLE_SYM_spr_index);
        pw(o, 0, ZOE_SHORT); pw(o, 4, w(m, (int8_t)m[SIDE] ? CORNERS : CORNERS + 4));
        if (flags & 0x80) memcpy(o + 32, m + OWN, 64);
        else { zoe_vu0(c, (kind & 0xFFFF) == 1 ? 0x990 : 0x910); memcpy(o + 32, &vf[24], 64); }
        sw_(HLE_SYM_spr_index, i ^ 1);
        sw_(HLE_SYM_packet_end, to + ZOE_SPRITE);
        hle_dma_from_spr(c, gw(HLE_SYM_spr_buffers + 4 * i), to, 0);
        if (!hle_in_intr) hle_safe_point(c, 7 * 50);
        c->r[2].d[0] = SX32(gw(HLE_SYM_spr_buffers + 4 * (i ^ 1)));
        before.to = to;
        return;
    }
    c->r[4].d[0] = SX32(a);
    HLE_CALL(zoeMaterial)(c);
    before.to = 0;
    if ((flags & 4) || h(m, MORE) || w(m, COUNT) > 48 || gw(HLE_SYM_packet_end) != to + ZOE_SPRITE) return;
    before.to = to; before.flags_kind = same; before.colour = w(m, COLOUR); before.textures = w(m, TEXTURES); before.prim = prim; before.alpha = w(m, PRIM + 4);
    before.texture = w(m, TEXTURE); before.count = w(m, COUNT);
}
HLE_FN(zoeParticle) { before.to = 0; particle(c, (uint32_t)c->r[4].d[0], (uint32_t)c->r[5].d[0] & 0xFFFF); before.to = 0; }

HLE_FN(zoeEffects)                                       /* a0 = the list's head */
{
    const uint32_t a = (uint32_t)c->r[4].d[0], end = a + 160, sp = (uint32_t)c->r[29].d[0];
    const uint8_t *list = at(a);
    R5900Reg128 *const vf = c->vu0.vf;
    zoe_vu0(c, 0x900);                                   /* the matrix stack is empty */
    if (h(list, 2) & 0x40) memcpy(&vf[28], list + OWN, 64);
    else zoe_vu0(c, 0xE38);
    uint32_t t = w(list, COUNT);
    before.to = 0;
    c->r[29].d[0] = SX32(sp - 80);
    for (uint32_t flags = h(at(t), 2); t != end;) {
        const uint8_t *p = at(t);
        const uint32_t next = w(p, NEXT);
        const uint8_t *q = at(next);
        for (int i = 0; i < 192; i += 32) __builtin_prefetch(q + i);
        if (!(flags & 2)) {
            const uint32_t fn = gw(DRAW_BY_TYPE + 4 * p[0]), kind = h(list, COLOUR);
            R5900Reg128 now[4];
            memcpy(now, &vf[28], 64);
            if (fn == PARTICLE) { particle(c, t, kind); memcpy(&vf[28], now, 64); }
            else {
                zoe_vu0(c, 0x8C0);                       /* on the stack */
                c->r[4].d[0] = SX32(t); c->r[5].d[0] = kind;
                rc_dispatch(c, fn);
                zoe_vu0(c, 0x8E0);
            }
        }
        t = next;
        if (t != end) { flags = h(at(t), 2); RC_BACKEDGE_AT(c, 0x0045B320u); }
    }
    before.to = 0;
    c->r[29].d[0] = SX32(sp);
}
