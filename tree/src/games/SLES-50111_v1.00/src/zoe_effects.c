/* zoe_effects.c - fire, smoke, dust: a list of single sprites, each with a matrix of its own, turned to the eye.
 *
 * Up to 870 a pass when a building comes down. The original goes through some ten small functions for each, keeps the matrix in use on the VU0's stack, and fills
 * in a packet of 336 bytes, of which all but 68 are as in the one before.
 *
 * So if such a packet follows one that differs in nothing else, only its short form is written: 96 bytes at the place where all of it would be, with a tag of its own.
 * zoe_draw.c takes it as it is, or fills in the rest from the one before. Only once that has asked for a list: for all else (the tests without a picture) packets are whole. */
#include <stdlib.h>
#include "hle.h"
#include "r5900_rt.h"
#include "zoe_mat.h"
#include "zoe.h"

void GUEST_FN(zoeParticle)(R5900Ctx *c);
void HLE_CALL(zoeParticle)(R5900Ctx *c);
void HLE_CALL(zoeMaterial)(R5900Ctx *c);                 /* zoe_packet.c */
int zoe_vu0(R5900Ctx *c, uint32_t addr);
uint32_t zoe_material(R5900Ctx *c, const uint8_t *m, uint8_t *o, uint8_t *more);      /* zoe_packet.c */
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

/* ------------------------------------------------------------------ by the fourth core, ahead of time
 * A pass draws the lists of the one before, and at its first walk (zoe_parts.c) all that they are made of is there. So the fourth core makes the packets of all of them
 * in a place of our own, and the game's thread only tells where they are (ZOE_ELSEWHERE). It reads the game's memory and writes none of it: what a particle notes about
 * itself is noted when its list is used, so one that is not leaves no trace. Nobody waits: of a list that is half done the first half is used. */
enum { LISTS = 64, SPRITES = ZOE_SLOTS / 3, PIECES = ZOE_PIECES / 3, HEAD = 192 };
uint8_t *zoe_extra, *zoe_corners;
ZoeNote zoe_note[ZOE_SLOTS];
int zd_be_class(int alpha) __attribute__((weak));        /* zoe_draw.h */
static struct List { uint32_t head, kind, flags, first; volatile uint32_t n, taken; } lists[LISTS];      /* first: of its packets; n: how many are ready */
static struct { uint32_t head, kind; } drawn[2][LISTS];  /* in the last pass and in this one: [seen_pass & 1] */
static struct { uint32_t a, next, note, eye[6], turns; } done_of[SPRITES];     /* the particle, the one after it, its new word at KIND; eye: all ones, nothing; turns: of the original's loop over the pieces */
static uint32_t nlists, lists_pass, ndrawn[2], seen_pass, part_of;      /* part_of: of zoe_extra, three in turn: the lists of a pass are read during the next one */
static R5900Ctx mine;                                    /* the fourth core's */
static void pass_is(uint32_t pass)
{
    if (seen_pass == pass) return;
    if (seen_pass + 1 != pass) ndrawn[~pass & 1] = 0;
    ndrawn[pass & 1] = 0; seen_pass = pass;
}
static struct View { uint32_t vf[32], at, eye[16], a, b; } view;
static void view_now(struct View *v, const R5900Ctx *c)
{
    v->at = w(hle_spr, 312);
    const uint8_t *eye = at(v->at);
    memcpy(v->vf, &c->vu0.vf[16], 128); memcpy(v->eye, eye, 64); v->a = w(eye, 168); v->b = w(eye, 248);
}
int zoe_effects_ahead(R5900Ctx *c)
{
    const uint32_t pass = (uint32_t)hle_mainloop_iters;
    const uint32_t last = ~pass & 1, now = pass & 1;
    nlists = 0;
    pass_is(pass);
    if (!zoe_short_sprites || !ndrawn[last]) return 0;
    if (!zoe_extra && !(zoe_extra = calloc(1, ZOE_EXTRA_SIZE + ZOE_SLOTS * 96))) return 0;
    zoe_corners = zoe_extra + ZOE_EXTRA_SIZE;
    part_of = (part_of + 1) % 3;
    mine.ram = c->ram; mine.ram_mask = c->ram_mask; mine.fcr31 = c->fcr31; mine.vu0 = c->vu0;
    view_now(&view, c);
    for (uint32_t i = 0; i < ndrawn[last]; i++) {
        uint32_t k = 0;                                  /* a few are drawn before anything else */
        while (k < ndrawn[now] && drawn[now][k].head != drawn[last][i].head) k++;
        if (k == ndrawn[now]) lists[nlists++] = (struct List){drawn[last][i].head, drawn[last][i].kind, h(at(drawn[last][i].head), 2), 0, 0, 0};
    }
    lists_pass = pass;
    return nlists != 0;
}
void zoe_effects_mate(void)
{
    R5900Ctx *const c = &mine;
    R5900Reg128 *const vf = c->vu0.vf;
    const uint8_t *const eye = at(view.at);
    uint8_t *const all = zoe_extra + part_of * SPRITES * ZOE_SPRITE;
    uint32_t k = 0, nmat = 0, npiece = 0;
    const uint32_t pieces = ZOE_SLOTS * ZOE_SPRITE + part_of * PIECES * 96;
    uint16_t mat[32];                                    /* the materials so far: their first packet */
    ZoeNote *const notes = zoe_note + part_of * SPRITES;
    for (uint32_t i = 0; i < nlists; i++) {
        struct List *const l = &lists[i];
        const uint8_t *const list = at(l->head);
        const uint32_t end = l->head + 160, kind = l->kind;
        R5900Reg128 now[4];
        uint32_t like[8] = {0};                          /* of the packet before */
        int has = 0, steps = 0;
        l->first = k;
        if (l->taken) continue;
        if (l->flags & 0x40) memcpy(&vf[28], list + OWN, 64); else zoe_vu0(c, 0xE38);
        memcpy(now, &vf[28], 64);
        if (!all_finite(now[0].w, 4)) continue;
        for (uint32_t t = w(list, COUNT), next; t != end && k < SPRITES && !l->taken && ++steps < 4096; t = next) {
            const uint8_t *const p = at(t);
            uint8_t m[HEAD] __attribute__((aligned(16)));
            next = w(p, NEXT);
            { const uint8_t *q = at(next); for (int j = 0; j < HEAD; j += 32) __builtin_prefetch(q + j); }
            const uint32_t flags = h(p, 2), prim = w(p, PRIM);
            if (flags & 2 || (gw(DRAW_BY_TYPE + 4 * p[0]) == PARTICLE && !w(p, COUNT))) continue;
            if (gw(DRAW_BY_TYPE + 4 * p[0]) != PARTICLE || (flags & 4) || h(p, MORE) || w(p, COUNT) > 240 || npiece + 6 > PIECES) break;      /* from here on as always */
            memcpy(m, p, HEAD);
            pw(m, KIND, (kind & 0xFFFF) | (uint32_t)m[SIDE] << 16 | 2u << 24);
            if (!gb(STILL) && !(m[SIDE] & 0x80)) { m[FRESH] = 1; m[SIDE] = (uint8_t)(1 - m[SIDE]); }
            memset(done_of[k].eye, 0xFF, 24);
            if ((prim & 7) == 6 && !(flags & 0x84)) { memcpy(m + OWN + 16, eye + 16, 12); memcpy(m + OWN, eye, 12); memcpy(done_of[k].eye, eye, 12); memcpy(done_of[k].eye + 3, eye + 16, 12); }
            if (flags & 0x400) memcpy(&vf[28], m + OWN, 64);
            else {
                memcpy(&vf[28], now, 64);
                if (!(flags & 0x4000)) vf[31].w[1] = f2u(u2f(vf[31].w[1]) * u2f(0x3F5FFFFFu));
                memcpy(&vf[4], m + OWN, 64);
                zoe_times(c, m + OWN);
            }
            uint8_t *const o = all + k * ZOE_SPRITE;
            const uint32_t is[8] = {flags | kind << 16, prim, w(m, COUNT), w(m, TEXTURE), w(m, TEXTURES), w(m, COLOUR), w(m, PRIM + 4), 1};
            const uint32_t count = w(m, COUNT);
            uint32_t turns = 0;
            if (count > 48) {                            /* the pieces lie elsewhere: the tags at the ends lead there and back */
                const uint32_t to = pieces + npiece * 96, n = (zoe_material(c, m, o, zoe_extra + to) - 21) / 6;
                uint8_t *const last_tag = zoe_extra + to + 96 * n - 16;
                pw(o, 320, 0x20000000); pw(o, 324, ZOE_EXTRA + to);
                pw(last_tag, 0, 0x20000000); pw(last_tag, 4, ZOE_EXTRA + (part_of * SPRITES + k + 1) * ZOE_SPRITE);
                npiece += n; turns = n - 1;
            } else if (has && !memcmp(is, like, sizeof is)) {
                pw(o, 0, ZOE_SHORT); pw(o, 4, w(m, (int8_t)m[SIDE] ? CORNERS : CORNERS + 4));
                if (flags & 0x80) memcpy(o + 32, m + OWN, 64);
                else { zoe_vu0(c, (kind & 0xFFFF) == 1 ? 0x990 : 0x910); memcpy(o + 32, &vf[24], 64); }
            } else if (zoe_material(c, m, o, NULL) * 16 != ZOE_SPRITE) break;
            ZoeNote note = {ZOE_NO_SPRITE, 0, 0, 0};
            if (count == 2) {
                uint8_t *const v = zoe_corners + (part_of * SPRITES + k) * 96;
                memcpy(v, at(w(m, (int8_t)m[SIDE] ? CORNERS : CORNERS + 4)), 96);
                note.cls = zd_be_class ? (uint8_t)zd_be_class((int)u2f(w(v, 76)) & 255) : (uint8_t)(int)u2f(w(v, 76)); note.off = (w(v, 92) & 0x8000) != 0;
                if (w(o, 0) == ZOE_SHORT) note.mat = notes[k - 1].mat;
                else {
                    uint32_t j = 0;
#define SAME(a, b, from, words) (!memcmp((a) + 4 * (from), (b) + 4 * (from), 4 * (words)))
                    for (; j < nmat; j++) { const uint8_t *q = all + mat[j] * ZOE_SPRITE; if (SAME(o, q, 60, 2) && SAME(o, q, 0, 7) && SAME(o, q, 26, 1) && SAME(o, q, 28, 49) && SAME(o, q, 78, 3) && SAME(o, q, 82, 2)) break; }
                    if (j == nmat && nmat < 32) mat[nmat++] = (uint16_t)k;
                    if (j < nmat) note.mat = mat[j];
                }
                note.like = has && notes[k - 1].mat == note.mat && notes[k - 1].cls == note.cls && !memcmp(v, v - 96, 8) && !memcmp(v + 48, v - 48, 12);
            }
            notes[k] = note;
            memcpy(like, is, sizeof is); has = 1;
            done_of[k].a = t; done_of[k].next = next; done_of[k].note = w(m, KIND); done_of[k].turns = turns;
            k++;
            __atomic_store_n(&l->n, k - l->first, __ATOMIC_RELEASE);
        }
        if (k == SPRITES) return;
    }
}
static uint32_t from_there(R5900Ctx *c, uint32_t a, uint32_t t)      /* takes what is ready of the list a; the particle to go on with */
{
    const uint8_t *const list = at(a);
    struct List *l = lists;
    while (l < lists + nlists && (l->head != a || l->taken)) l++;
    if (l == lists + nlists) return t;
    const uint32_t n = __atomic_load_n(&l->n, __ATOMIC_ACQUIRE);
    l->taken = 1;
    struct View v;
    view_now(&v, c);
    if (!n || l->kind != h(list, COLOUR) || l->flags != h(list, 2) || memcmp(&v, &view, sizeof v)) return t;
    if (!hle_in_intr) hle_safe_point(c, 50);
    const uint32_t to = gw(HLE_SYM_packet_end), i = gw(HLE_SYM_spr_index) ^ (n & 1);
    uint8_t *const o = at(to);
    pw(o, 0, ZOE_ELSEWHERE); pw(o, 4, ZOE_EXTRA + (part_of * SPRITES + l->first) * ZOE_SPRITE); pw(o, 8, n); pw(o, 12, 0);
    uint32_t turns = 0;
    for (uint32_t j = l->first; j < l->first + n; j++) {
        turns += done_of[j].turns;
        uint8_t *const p = at(done_of[j].a);
        if (j + 4 < l->first + n) { const uint8_t *q = at(done_of[j + 4].a); __builtin_prefetch(q + OWN, 1); __builtin_prefetch(q + KIND, 1); }
        pw(p, KIND, done_of[j].note);
        if (done_of[j].eye[0] != ~0u) { memcpy(p + OWN, done_of[j].eye, 12); memcpy(p + OWN + 16, done_of[j].eye + 3, 12); }
    }
    sw_(HLE_SYM_spr_index, i);
    sw_(HLE_SYM_packet_end, to + 16);
    hle_dma_from_spr(c, gw(HLE_SYM_spr_buffers + 4 * (i ^ 1)), to, 0);
    if (!hle_in_intr) hle_safe_point(c, n * 8 * 50 - 50);
    c->r[2].d[0] = SX32(gw(HLE_SYM_spr_buffers + 4 * i));
    if (turns) zoe_ran(c, turns, 0x00459E10u);
    zoe_ran(c, n, 0x0045B320u);
    return done_of[l->first + n - 1].next;
}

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
    if (zoe_short_sprites) {
        const uint32_t pass = (uint32_t)hle_mainloop_iters;
        uint32_t *const n = &ndrawn[pass & 1];
        pass_is(pass);
        if (t != end && *n < LISTS) { drawn[pass & 1][*n].head = a; drawn[pass & 1][(*n)++].kind = h(list, COLOUR); }
        if (lists_pass == pass) t = from_there(c, a, t);
    }
    c->r[29].d[0] = SX32(sp - 80);
    for (uint32_t flags = t != end ? h(at(t), 2) : 0; t != end;) {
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
