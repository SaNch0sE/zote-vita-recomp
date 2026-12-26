/* zoe_blocks.h - a 256-byte block of a paletted texture in the GS's order, to lines. The order comes from the caller: to[i] is the place in the
 * block of pixel i, line by line, in bytes (8 bits, 16x16) or half bytes (4 bits, 32x16). */
#ifndef ZOE_BLOCKS_H
#define ZOE_BLOCKS_H
#include <stdint.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
/* A line's pixels all come from the 64 bytes of its four lines (a "column"): eight at a time are picked from there. */
typedef struct { uint8_t from[2][256]; int8_t by[2][256]; int ready; } BlockPick;      /* 4 bits: for the left and the right pixel of each byte, and how to shift it there */
static inline uint8x8_t block_pick(uint8x8x4_t lo, uint8x8x4_t hi, const uint8_t *from)
{
    uint8x8_t i = vld1_u8(from);
    return vtbx4_u8(vtbl4_u8(lo, i), hi, vsub_u8(i, vdup_n_u8(32)));
}
static void block_lines(const uint16_t *to, int bits, const uint8_t *s, uint8_t *d, uint32_t stride)
{
    static BlockPick picks[2];
    BlockPick *p = picks + (bits == 4);
    if (!p->ready) {
        for (int i = 0; i < 256; i++) {
            if (bits == 8) { p->from[0][i] = to[i] & 63; continue; }
            for (int k = 0; k < 2; k++) { p->from[k][i] = to[2 * i + k] >> 1 & 63; p->by[k][i] = (int8_t)(4 * k - 4 * (to[2 * i + k] & 1)); }
        }
        p->ready = 1;
    }
    for (int n = 0; n < 256; n += 64, s += 64) {
        uint8x8x4_t lo = {{vld1_u8(s), vld1_u8(s + 8), vld1_u8(s + 16), vld1_u8(s + 24)}}, hi = {{vld1_u8(s + 32), vld1_u8(s + 40), vld1_u8(s + 48), vld1_u8(s + 56)}};
        for (int i = n; i < n + 64; i += 16, d += stride) for (int k = 0; k < 16; k += 8) {
            uint8x8_t v = block_pick(lo, hi, p->from[0] + i + k);
            if (bits == 4) v = vbsl_u8(vdup_n_u8(15), vshl_u8(v, vld1_s8(p->by[0] + i + k)), vshl_u8(block_pick(lo, hi, p->from[1] + i + k), vld1_s8(p->by[1] + i + k)));
            vst1_u8(d + k, v);
        }
    }
}
#else
static void block_lines(const uint16_t *to, int bits, const uint8_t *s, uint8_t *d, uint32_t stride)
{
    if (bits == 8) for (int j = 0; j < 16; j++, d += stride, to += 16) for (int i = 0; i < 16; i++) d[i] = s[to[i]];
    else for (int j = 0; j < 16; j++, d += stride, to += 32) for (int i = 0; i < 16; i++)
        d[i] = (uint8_t)((s[to[2 * i] >> 1] >> 4 * (to[2 * i] & 1) & 15) | (s[to[2 * i + 1] >> 1] >> 4 * (to[2 * i + 1] & 1) & 15) << 4);
}
#endif
#endif
