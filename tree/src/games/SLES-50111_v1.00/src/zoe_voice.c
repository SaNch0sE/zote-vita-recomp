/* zoe_voice.c - how loud a line of speech is in three bands, for the pictures of a scene.
 *
 * The sound chip plays the speech of a scene; the game decodes the same ADPCM blocks once more and sends the samples through three
 * oscillators, each tuned to a band, to know the highest swing of each. The original turns every sample from a 64-bit integer into
 * a float with the compiler's library for doubles, which the EE does in integers: 18 % of core 0 in the scene after the Tempest
 * fight. A sample is limited to 22 bits, so one conversion gives the same float. The same bits come out, in the original's order of
 * sums; also its oddity: the 28 samples are those of the first block for every block, only the header is each block's own. */
#include <string.h>
#include "hle.h"
#include "r5900_rt.h"

void GUEST_FN(zoeVoiceBands)(R5900Ctx *c);

enum { LAST = 0, BEFORE = 8, BEFORE2 = 16, PEAKS = 24, BAND = 48, BAND_SIZE = 24, POS = 8, SPEED = 16 };     /* a band: peak, position, speed */
enum { FILTER1 = 0x49E320, FILTER2 = 0x49E348, TUNING = 0x4CEFC8 };              /* 5 factors each; three floats a band */

static inline uint8_t *at(uint32_t a) { return hle_ram + (a & (HLE_RAM_SIZE - 1)); }
static inline int64_t d(const uint8_t *p) { int64_t v; memcpy(&v, p, 8); return v; }
static inline float f(const uint8_t *p) { float v; memcpy(&v, p, 4); return v; }
static inline void pf(uint8_t *p, float v) { memcpy(p, &v, 4); }
static inline int sane(float v) { return (f2u(v) & 0x7FFFFFFFu) < 0x60000000u; }     /* no clamping of the EE's can come up from here */

typedef struct { float push, mass, pull, pos, speed, peak; } Band;
static inline void swing(Band *b, float in)
{
    float v = ((in - b->pos * b->pull) + b->push * b->speed) / b->mass, a = __builtin_fabsf(v);
    if (b->peak < a) b->peak = a;
    b->speed = v;
    b->pos += (v + v) * u2f(0x373E37C6u);                /* 1/88200 */
}

HLE_FN(zoeVoiceBands)                                    /* a0: where to put the samples, or 0; a1: the blocks, a2 bytes; a3: the state */
{
    const uint32_t out = (uint32_t)c->r[4].d[0], state = (uint32_t)c->r[7].d[0];
    const int32_t size = (int32_t)c->r[6].d[0];
    const uint8_t *in = at((uint32_t)c->r[5].d[0]);
    uint8_t *s = at(state);
    Band b[3];
    int ok = size > 0 && !out;
    for (int i = 0; i < 3; i++) {
        const uint8_t *t = at(TUNING + 12 * i);
        b[i] = (Band){f(t + 4), f(t) + f(t + 4), f(t + 8), f(s + BAND + BAND_SIZE * i + POS), f(s + BAND + BAND_SIZE * i + SPEED), 0};
        ok &= sane(b[i].pos) && sane(b[i].speed);
    }
    if (!ok) { GUEST_FN(zoeVoiceBands)(c); return; }

    int32_t nibble[28];
    for (int i = 0; i < 28; i++) nibble[i] = (int32_t)((uint32_t)in[2 + i / 2] << (i & 1 ? 24 : 28)) >> 28;
    int64_t last = d(s + LAST), p1 = d(s + BEFORE), p2 = d(s + BEFORE2);
    int32_t done = 0, over = 0;
    for (int32_t k = 0; k < size; k += 16) {
        const uint8_t *head = in + k;
        if (head[1] == 7) { over = 1; break; }
        const int64_t f1 = d(at(FILTER1 + 8 * (head[0] >> 4))), f2 = d(at(FILTER2 + 8 * (head[0] >> 4)));
        const int up = (18 - (head[0] & 15)) & 63;
        for (int i = 0; i < 28; i++) {
            last = (int64_t)((uint64_t)(int64_t)nibble[i] << up) + ((int64_t)((uint64_t)p1 * (uint64_t)f1 - (uint64_t)p2 * (uint64_t)f2) >> 6);
            int64_t v = last + 32;
            v = v > 0x1FFFC0 ? 0x1FFFC0 : v < -0x200000 ? -0x200000 : v;
            p2 = p1; p1 = v;
            const float x = (float)(int32_t)v * (1 / 65536.f);
            swing(&b[0], x); swing(&b[1], x); swing(&b[2], x);
        }
        done += 28;
    }
    if (done) { memcpy(s + LAST, &last, 8); memcpy(s + BEFORE, &p1, 8); memcpy(s + BEFORE2, &p2, 8); }
    /* the block that ends the speech ends the function too, and only the first band is noted */
    for (int i = 0; i < (over ? 1 : 3); i++) {
        uint8_t *to = s + BAND + BAND_SIZE * i;
        pf(to, b[i].peak); pf(to + POS, b[i].pos); pf(to + SPEED, b[i].speed);
        if (!over) pf(s + PEAKS + 4 * i, b[i].peak);
    }
    c->r[2].d[0] = (uint64_t)(int64_t)done;
}
