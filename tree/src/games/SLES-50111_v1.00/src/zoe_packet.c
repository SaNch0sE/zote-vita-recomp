/* zoe_packet.c - the head of a material's drawing packet: matrix, lights, GS registers and one unpack chain per 48 vertices.
 *
 * About 570 times per main-loop pass in the first level, 40 fields each. Translated, every field was a store to the scratchpad
 * with its address check; here the packet is written where it lies. Same bytes, same order of waits as the original. */
#include "hle.h"
#include "r5900_rt.h"

void HLE_CALL(zoeSprBuffer)(R5900Ctx *c);                /* zoe_spr.c */
void HLE_CALL(zoeSprFlush)(R5900Ctx *c);

#define CONST_A 0x004DC180u                              /* DMA tag and unpack for the matrix block */
#define CONST_B 0x004DC1F0u
#define PER_PRIM 0x004AA6D8u                             /* by primitive type */
#define OVERLAP 0x004AA6F8u                              /* vertices a strip repeats when it is split */

static inline uint8_t *at(uint32_t a) { return a >> 28 == 7 ? hle_spr + (a & 0x3FFF) : hle_ram + (a & (HLE_RAM_SIZE - 1)); }
static inline uint32_t w(const uint8_t *p, int o) { uint32_t v; memcpy(&v, p + o, 4); return v; }
static inline uint16_t h(const uint8_t *p, int o) { uint16_t v; memcpy(&v, p + o, 2); return v; }
static inline float f(const uint8_t *p, int o) { return u2f(f_in(w(p, o))); }
static inline void pw(uint8_t *p, int o, uint32_t v) { memcpy(p + o, &v, 4); }
static inline void pd(uint8_t *p, int o, uint32_t lo, uint32_t hi) { pw(p, o, lo); pw(p, o + 4, hi); }
static inline void pf(uint8_t *p, int o, float v) { memcpy(p + o, &v, 4); }

uint32_t zoe_material(R5900Ctx *c, const uint8_t *m, uint8_t *o, uint8_t *more);
uint32_t zoe_material(R5900Ctx *c, const uint8_t *m, uint8_t *o, uint8_t *more)       /* the packet for m to o; its length in quadwords. more: where the pieces after the
                                                          * first go, for the fourth core, which has no turns to give; NULL: behind it, as the game has them */
{
    uint32_t count = w(m, 140), n = count > 47 ? 48 : count, flags = h(m, 2), prim = w(m, 128), extra = h(m, 164);

    memcpy(o, at(CONST_A), 16);
    pw(o, 20, gw(PER_PRIM + 4 * (prim & 7)));
    pw(o, 24, (prim & 7) == 6);
    pd(o, 272, flags & 8 ? 1 : 97, 0);

    uint32_t program = 7368 / 8, light = 0;
    if (!(flags & 4)) {
        if (flags & 0x80) memcpy(o + 32, m + 32, 64);
        else {
            int other = h(m, 144) == 1;
            rt_vu0_callms(c, other ? 0x00459A9Cu : 0x00459AC0u, other ? 0x990 : 0x910);
            if (other) program = 7896 / 8;
            pw(o, 104, w(at(w(hle_spr, 312)), other ? 248 : 168));
            light = w(m, 120) ^ 0x80000000u;
            memcpy(o + 32, &c->vu0.vf[24], 64);
        }
    } else {
        memcpy(o + 32, &c->vu0.vf[28], 64);
        if (!(flags & 0x40)) {
            const uint8_t *s = at(w(hle_spr, 312));
            float sx = f(s, 548), sy = f(s, 552);
            pf(o, 32, f(o, 32) * sx);
            pf(o, 48, f(o, 48) * sx);
            pf(o, 36, f(o, 36) * sy);
            pf(o, 52, f(o, 52) * sy);
        }
        if (!(flags & 0x20)) {
            pf(o, 80, f(o, 80) + u2f(0x44DFF000u));
            float y = f(o, 84) * 0.5f;
            if (!(flags & 0x4000)) y = y * u2f(0x3F924925u);
            pf(o, 84, y + u2f(0x44EFF800u));
        }
    }
    pw(o, 16, program);
    pw(o, 168, light);

    const uint8_t *k = at(CONST_B);
    memcpy(o + 112, k, 48);
    pw(o, 160, n);
    pw(o, 164, extra + 5);
    pw(o, 172, 0);
    pd(o, 176, 0x8000u, 0x30004000u | w(m, 132) << 15);
    pd(o, 184, 1042, 0);
    pd(o, 192, n | 0x8000u, 0x30004000u | prim << 15);
    pd(o, 200, 1042, 0);
    memcpy(o + 208, k + 96, 16);

    const uint8_t *t = at(w(at(w(m, 124)), 12) + (w(m, 136) << 5));
    uint32_t second = (prim & 0x200) != 0;               /* the GS context the registers are for */
    pd(o, 224, extra ? 4 : 0x8004u, 0x10000000u);
    pd(o, 232, 14, 0);
    memcpy(o + 240, t, 8);
    pd(o, 248, 6 + second, 0);
    memcpy(o + 256, t + 16, 8);
    pd(o, 264, 8 + second, 0);
    pd(o, 280, 20 + second, 0);
    pd(o, 288, t[24], t[25]);
    pd(o, 296, 66 + second, 0);

    uint32_t verts = w(m, (int8_t)m[146] ? 148 : 152);
    pw(o, 304, 0x30000000u | 3 * n);
    pw(o, 308, verts);
    pw(o, 312, 0);
    pw(o, 316, 0x6C008000u | (extra + 245) | 3 * n << 16);
    uint8_t *q = o + 320;
    uint32_t quads = 21;
    if (extra) {
        pw(q, 0, 0x30000000u | extra);
        pw(q, 4, w(m, 156));
        pw(q, 8, 0);
        pw(q, 12, 0x6C0080F5u | extra << 16);
        q += 16; quads++;
    }
    pw(q, 0, 0x10000000u);
    pw(q, 8, 0x13000000u);
    pw(q, 12, 0x17000000u);
    q += 16;
    if (more) q = more;
    for (uint32_t done = n; done < count; quads += 6) {
        done -= gw(OVERLAP + 4 * (prim & 7));
        n = count - done > 47 ? 48 : count - done;
        pw(q, 0, 0x10000003u);
        pw(q, 8, 0);
        pw(q, 12, 0x6C038002u);
        pw(q, 16, n);
        pw(q, 20, 0);
        memcpy(q + 24, o + 168, 24);
        pd(q, 48, n | 0x8000u, 0x30004000u | prim << 15);
        pd(q, 56, 1042, 0);
        pw(q, 64, 0x30000000u | 3 * n);
        pw(q, 68, verts + 48 * done);
        pw(q, 72, 0);
        pw(q, 76, 0x6C0080F0u | 3 * n << 16);
        pw(q, 80, 0x10000000u);
        pw(q, 88, 0x17000000u);
        pw(q, 92, 0);
        q += 96;
        done += n;
        if (done < count && !more) RC_BACKEDGE_AT(c, 0x00459E10u);
    }
    return quads;
}
HLE_FN(zoeMaterial)
{
    const uint8_t *m = at((uint32_t)c->r[4].d[0]);
    HLE_CALL(zoeSprBuffer)(c);
    c->r[4].d[0] = zoe_material(c, m, at((uint32_t)c->r[2].d[0]), NULL);
    HLE_CALL(zoeSprFlush)(c);
}
