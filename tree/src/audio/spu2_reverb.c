/* spu2_reverb.c - see spu2_reverb.h */
#include "spu2_reverb.h"
#include <string.h>

/* "hall" */
const Spu2RevPreset spu2_rev_hall = {
    0x01A5, 0x0139, 0x6000, 0x5000, 0x4C00, (int16_t)0xB800, (int16_t)0xBC00, (int16_t)0xC000, 0x6000, 0x5C00,
    0x15BA, 0x11BB, 0x14C2, 0x10BD, 0x11BC, 0x0DC1, 0x11C0, 0x0DC3, 0x0DC0, 0x09C1, 0x0BC4, 0x07C1, 0x0A00, 0x06CD,
    0x09C2, 0x05C1, 0x05C0, 0x041A, 0x0274, 0x013A, (int16_t)0x8000, (int16_t)0x8000};

#define QUIET_AFTER (48000u * 6)        /* the longest tail; then the unit rests until something comes in */
#define MASK (SPU2_REV_WORDS - 1u)

/* the half-band low-pass: taps 0, 2, 4 ... 38 (symmetric) and the middle one, 0x4000 */
static const int16_t FIR[20] = {-0x0001, 0x0002, -0x000A, 0x0023, -0x0067, 0x010A, -0x0268, 0x0534, -0x0B90, 0x2806,
                                0x2806, -0x0B90, 0x0534, -0x0268, 0x010A, -0x0067, 0x0023, -0x000A, 0x0002, -0x0001};

static int32_t sat(int32_t x) { return x < -32768 ? -32768 : x > 32767 ? 32767 : x; }

void spu2_rev_set(Spu2Reverb *r, const Spu2RevPreset *p)
{
    memset(r, 0, sizeof *r);
    r->p = p;
    r->quiet = QUIET_AFTER;
}

#define M(a) r->mem[(pos + (a)) & MASK]
#define MUL(a, b) (((int32_t)(a) * (int32_t)(b)) >> 15)

static int32_t reflect(Spu2Reverb *r, uint32_t pos, int32_t in, uint32_t m, uint32_t d)
{
    const Spu2RevPreset *p = r->p;
    int32_t old = M(m * 4u - 1u), v = sat(in + MUL(M(d * 4u), p->vWALL));
    v = sat(old + (int32_t)(((int64_t)(v - old) * p->vIIR) >> 15));
    return v;
}

static int32_t side(Spu2Reverb *r, uint32_t pos, uint32_t c1, uint32_t c2, uint32_t c3, uint32_t c4, uint32_t a1, uint32_t a2)
{
    const Spu2RevPreset *p = r->p;
    int32_t o = sat(MUL(M(c1 * 4u), p->vCOMB1) + MUL(M(c2 * 4u), p->vCOMB2) + MUL(M(c3 * 4u), p->vCOMB3) +
                    MUL(M(c4 * 4u), p->vCOMB4));
    int32_t d = M((a1 - p->dAPF1) * 4u), w = sat(o - MUL(d, p->vAPF1));
    M(a1 * 4u) = (int16_t)w;
    o = sat(MUL(w, p->vAPF1) + d);
    d = M((a2 - p->dAPF2) * 4u);
    w = sat(o - MUL(d, p->vAPF2));
    M(a2 * 4u) = (int16_t)w;
    return sat(MUL(w, p->vAPF2) + d);
}

void spu2_rev_run(Spu2Reverb *r, int32_t *l, int32_t *rr, uint32_t n)
{
    const Spu2RevPreset *p = r->p;
    if (!p) { memset(l, 0, n * sizeof *l); memset(rr, 0, n * sizeof *rr); return; }
    int32_t any = 0;
    for (uint32_t i = 0; i < n; i++) any |= l[i] | rr[i];
    if (any) r->quiet = 0;
    else if (r->quiet >= QUIET_AFTER) return;            /* 0 in, 0 out */
    else r->quiet += n;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t ip = r->in_pos = (r->in_pos + 1) & 63u;
        r->in[0][ip] = (int16_t)sat(l[i]);
        r->in[1][ip] = (int16_t)sat(rr[i]);
        if (r->phase ^= 1u) {                              /* every second sample: one step of the unit */
            int32_t x[2];
            for (int c = 0; c < 2; c++) {
                const int16_t *h = r->in[c];
                int32_t a = h[(ip - 19u) & 63u] * 0x4000;
                for (uint32_t k = 0; k < 20; k++) a += FIR[k] * h[(ip - 2u * k) & 63u];
                x[c] = sat(a >> 15);
            }
            uint32_t pos = r->pos;
            int32_t li = MUL(x[0], p->vLIN), ri = MUL(x[1], p->vRIN);
            int32_t ls = reflect(r, pos, li, p->mLSAME, p->dLSAME), rs = reflect(r, pos, ri, p->mRSAME, p->dRSAME);
            int32_t ld = reflect(r, pos, li, p->mLDIFF, p->dRDIFF), rd = reflect(r, pos, ri, p->mRDIFF, p->dLDIFF);
            M(p->mLSAME * 4u) = (int16_t)ls;
            M(p->mRSAME * 4u) = (int16_t)rs;
            M(p->mLDIFF * 4u) = (int16_t)ld;
            M(p->mRDIFF * 4u) = (int16_t)rd;
            uint32_t op = r->out_pos = (r->out_pos + 1) & 31u;
            r->out[0][op] = (int16_t)side(r, pos, p->mLCOMB1, p->mLCOMB2, p->mLCOMB3, p->mLCOMB4, p->mLAPF1, p->mLAPF2);
            r->out[1][op] = (int16_t)side(r, pos, p->mRCOMB1, p->mRCOMB2, p->mRCOMB3, p->mRCOMB4, p->mRAPF1, p->mRAPF2);
            r->pos = (pos + 1u) & MASK;
            for (int c = 0; c < 2; c++) {                    /* back to 48 kHz: on this sample the 20 outer taps */
                int32_t a = 0;
                for (uint32_t k = 0; k < 20; k++) a += FIR[k] * r->out[c][(op - k) & 31u];
                (c ? rr : l)[i] = sat(a >> 14);
            }
        } else {                                           /* and on the other the middle one */
            uint32_t op = r->out_pos;
            l[i] = r->out[0][(op - 9u) & 31u];
            rr[i] = r->out[1][(op - 9u) & 31u];
        }
    }
}
