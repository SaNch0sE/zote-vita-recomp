/* gs_ref.h - reference picture on the PC (see gs_ref.c) */
#ifndef GS_REF_H
#define GS_REF_H
#include <stdint.h>
#include <stdio.h>
void gsr_dma(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr);   /* channel 1 (VIF1) or 2 (GIF) started */
void gsr_shot(const char *file);         /* the picture on screen, as PPM */
void gsr_vram(const char *file);         /* the 4 MB of GS memory */
void gsr_stats(void);                    /* log and clear the counters */
extern int gsr_draw;                     /* 0: only transfers, no VU1 and no pixels */
extern int gsr_census;                   /* gsr_stats also lists the states drawn with */
extern FILE *gsr_vif;                    /* VIF1 commands are listed here, with their addresses */
extern int gsr_log;                      /* so many primitives go to the log */
extern void (*gsr_on_run)(uint32_t pc, const uint8_t *vumem, const uint8_t *micro, uint32_t top);   /* before a VU1 program */
/* for a renderer with its own vertices that wants the same pixels: 1 to 3 vertices of one primitive; x, y in 1/16 */
typedef struct { uint32_t prim; uint64_t tex0, clamp, tex1, alpha, test, frame, zbuf, scissor, xyoffset, texa, fogcol, colclamp, pabe, fba; } GsrState;
typedef struct { float s, t, q; int32_t x, y; uint32_t z; uint8_t c[4]; int fog; } GsrVert;
void gsr_prim(const GsrState *g, const GsrVert *v, int n);
void gsr_new_clut(void);                 /* palettes may have changed */
uint32_t gsr_texel_index(uint64_t tex0, uint32_t x, uint32_t y);
extern uint8_t gsm[0x400000];            /* the GS memory */
#endif
