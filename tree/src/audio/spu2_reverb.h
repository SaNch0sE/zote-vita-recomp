/* spu2_reverb.h - the reverb unit of one SPU2 core, as psx-spx describes it ("SPU Reverb Formula"): at half the sample
 * rate, four reflections into a wall filter, four combs, two all-pass filters, with the 39-tap low-pass on both sides.
 * The delay lines live in their own memory, not in the SPU RAM image. */
#ifndef SPU2_REVERB_H
#define SPU2_REVERB_H

#include <stdint.h>

#define SPU2_REV_WORDS 0x8000u          /* delay memory, in samples; a power of two, larger than any preset */

typedef struct Spu2RevPreset {          /* register order and units of psx-spx; addresses in 8 bytes = 4 samples */
    uint16_t dAPF1, dAPF2;
    int16_t vIIR, vCOMB1, vCOMB2, vCOMB3, vCOMB4, vWALL, vAPF1, vAPF2;
    uint16_t mLSAME, mRSAME, mLCOMB1, mRCOMB1, mLCOMB2, mRCOMB2, dLSAME, dRSAME, mLDIFF, mRDIFF, mLCOMB3, mRCOMB3, mLCOMB4,
        mRCOMB4, dLDIFF, dRDIFF, mLAPF1, mRAPF1, mLAPF2, mRAPF2;
    int16_t vLIN, vRIN;
} Spu2RevPreset;

extern const Spu2RevPreset spu2_rev_hall;

typedef struct Spu2Reverb {
    const Spu2RevPreset *p;             /* 0 = off */
    uint32_t pos, phase, quiet;         /* quiet: input samples since the last one that was not 0 */
    int16_t in[2][2][64], out[2][64];   /* histories of the two filters: 32 samples each, twice in a row, so that the last 20 always lie
                                         * together. in: [side][odd or even sample] */
    uint32_t in_pos, out_pos;
    int16_t mem[SPU2_REV_WORDS];
} Spu2Reverb;

void spu2_rev_set(Spu2Reverb *r, const Spu2RevPreset *p);
/* n samples at 48 kHz: l, r in, the wet signal (before the effect volume) out, in place */
void spu2_rev_run(Spu2Reverb *r, int32_t *l, int32_t *rr, uint32_t n);

#endif
