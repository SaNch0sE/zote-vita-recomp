/* gs_mem.h - the layout of the GS's 4 MB: pages, blocks, columns. Define GS_MEM (uint8_t *) before including it.
 * Written from the public hardware documentation. */
#ifndef GS_MEM_H
#define GS_MEM_H
#include <stdint.h>
static const uint8_t B32[4][8] = {{0,1,4,5,16,17,20,21},{2,3,6,7,18,19,22,23},{8,9,12,13,24,25,28,29},{10,11,14,15,26,27,30,31}};
static const uint8_t B16[8][4] = {{0,2,8,10},{1,3,9,11},{4,6,12,14},{5,7,13,15},{16,18,24,26},{17,19,25,27},{20,22,28,30},{21,23,29,31}};
static const uint8_t B16S[8][4] = {{0,2,16,18},{1,3,17,19},{8,10,24,26},{9,11,25,27},{4,6,20,22},{5,7,21,23},{12,14,28,30},{13,15,29,31}};
static const uint8_t C32[2][8] = {{0,1,4,5,8,9,12,13},{2,3,6,7,10,11,14,15}};
static const uint8_t C16[2][16] = {{0,2,8,10,16,18,24,26,1,3,9,11,17,19,25,27},{4,6,12,14,20,22,28,30,5,7,13,15,21,23,29,31}};
static const uint8_t C8[8][16] = {
    {0,4,16,20,32,36,48,52,2,6,18,22,34,38,50,54},{8,12,24,28,40,44,56,60,10,14,26,30,42,46,58,62},
    {33,37,49,53,1,5,17,21,35,39,51,55,3,7,19,23},{41,45,57,61,9,13,25,29,43,47,59,63,11,15,27,31},
    {96,100,112,116,64,68,80,84,98,102,114,118,66,70,82,86},{104,108,120,124,72,76,88,92,106,110,122,126,74,78,90,94},
    {65,69,81,85,97,101,113,117,67,71,83,87,99,103,115,119},{73,77,89,93,105,109,121,125,75,79,91,95,107,111,123,127}};
static inline uint32_t c4(uint32_t x, uint32_t y)               /* nibble in a 32x16 block */
{
    static const uint8_t a[8] = {0,8,32,40,64,72,96,104};
    uint32_t col = y >> 2, r = y & 3, i = x & 7, base = (x >> 3) * 2;
    if (((r >> 1) ^ (col & 1))) i ^= 4;                  /* the second half of a column swaps its words */
    return col * 128 + base + a[i] + ((r & 1) ? 16 : 0) + ((r >> 1) ? 1 : 0);
}

enum { P32 = 0, P24 = 1, P16 = 2, P16S = 10, P8 = 0x13, P4 = 0x14, P8H = 0x1B, P4HL = 0x24, P4HH = 0x2C, Z32 = 0x30, Z24 = 0x31,
       Z16 = 0x32, Z16S = 0x3A };

/* unit index (word, halfword, byte or nibble) of a pixel; bp in blocks of 256 bytes, bw in 64 pixels */
static inline uint32_t addr(int psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    uint32_t b, z = (psm & 0x30) == 0x30 && psm >= 0x30 ? 24 : 0;
    switch (psm) {
    default:                                             /* 32-bit layouts */
        b = bp + ((y >> 5) * bw + (x >> 6)) * 32 + (B32[y >> 3 & 3][x >> 3 & 7] ^ z);
        return ((b & 0x3FFF) * 64 + (y >> 1 & 3) * 16 + C32[y & 1][x & 7]) & 0xFFFFF;
    case P16: case Z16:
        b = bp + ((y >> 6) * bw + (x >> 6)) * 32 + (B16[y >> 3 & 7][x >> 4 & 3] ^ z);
        return ((b & 0x3FFF) * 128 + (y >> 1 & 3) * 32 + C16[y & 1][x & 15]) & 0x1FFFFF;
    case P16S: case Z16S:
        b = bp + ((y >> 6) * bw + (x >> 6)) * 32 + (B16S[y >> 3 & 7][x >> 4 & 3] ^ z);
        return ((b & 0x3FFF) * 128 + (y >> 1 & 3) * 32 + C16[y & 1][x & 15]) & 0x1FFFFF;
    case P8:
        b = bp + ((y >> 6) * (bw >> 1) + (x >> 7)) * 32 + B32[y >> 4 & 3][x >> 4 & 7];
        return ((b & 0x3FFF) * 256 + (y >> 3 & 1) * 128 + C8[y & 7][x & 15]) & 0x3FFFFF;
    case P4:
        b = bp + ((y >> 7) * (bw >> 1) + (x >> 7)) * 32 + B16[y >> 4 & 7][x >> 5 & 3];
        return ((b & 0x3FFF) * 512 + c4(x & 31, y & 15)) & 0x7FFFFF;
    }
}
#define M32 ((uint32_t *)(void *)GS_MEM)
#define M16 ((uint16_t *)(void *)GS_MEM)
static inline uint32_t rd(int psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    uint32_t a = addr(psm, bp, bw, x, y);
    switch (psm) {
    case P32: case Z32: return M32[a];
    case P24: case Z24: return M32[a] & 0xFFFFFF;
    case P16: case P16S: case Z16: case Z16S: return M16[a];
    case P8: return GS_MEM[a];
    case P4: return GS_MEM[a >> 1] >> (a & 1) * 4 & 15;
    case P8H: return M32[a] >> 24;
    case P4HL: return M32[a] >> 24 & 15;
    case P4HH: return M32[a] >> 28;
    }
    return 0;
}
static inline void wr(int psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t v)
{
    uint32_t a = addr(psm, bp, bw, x, y), *w = &M32[a & 0xFFFFF];
    switch (psm) {
    case P32: case Z32: *w = v; break;
    case P24: case Z24: *w = (*w & 0xFF000000u) | (v & 0xFFFFFF); break;
    case P16: case P16S: case Z16: case Z16S: M16[a] = (uint16_t)v; break;
    case P8: GS_MEM[a] = (uint8_t)v; break;
    case P4: GS_MEM[a >> 1] = (uint8_t)((a & 1) ? (GS_MEM[a >> 1] & 15) | (v & 15) << 4 : (GS_MEM[a >> 1] & 0xF0) | (v & 15)); break;
    case P8H: *w = (*w & 0xFFFFFF) | v << 24; break;
    case P4HL: *w = (*w & 0xF0FFFFFF) | (v & 15) << 24; break;
    case P4HH: *w = (*w & 0x0FFFFFFF) | (v & 15) << 28; break;
    }
}
static inline int bpp(int psm)
{
    switch (psm) {
    case P32: case Z32: return 32;
    case P24: case Z24: return 24;
    case P16: case P16S: case Z16: case Z16S: return 16;
    case P8: case P8H: return 8;
    default: return 4;
    }
}

#endif
