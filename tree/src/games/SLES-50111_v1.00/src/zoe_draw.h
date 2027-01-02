/* zoe_draw.h - from the lists the game sends to VIF1/GIF to draw calls. Portable; a back end draws them:
 * host/zoe_draw_host.c (the reference's pixels, to compare) or the Vita's GXM one. */
#ifndef ZOE_DRAW_H
#define ZOE_DRAW_H
#include <stdint.h>

typedef struct { int16_t p[3], w1, n[3], w2, uv[2]; uint8_t c[4]; } ZdVertI;    /* models: as the game stores them; w1, w2 = weights */
typedef struct { float p[3], uv[3]; uint8_t c[4]; } ZdVertF;                    /* 2D and effects */

enum { ZD_LIT,        /* 017 05e 0a5 106: lights from the normal */
       ZD_TINT,       /* 24f 27b: colour per vertex, fog */
       ZD_TINT_POINT, /* 2d6 30e: ... and one point light */
       ZD_FLAT,       /* 399: colour per vertex, matrix straight to the screen */
       ZD_FLAT_CLIP,  /* 3db: colour per vertex, matrix to clip space */
       ZD_ENV_POS,    /* 660: again the previous batch, texture position from the position */
       ZD_ENV_NORMAL, /* 6a6: ... from the normal */
       ZD_BEND,       /* 6e8: ... from the place on the screen, moved by the normal (the picture behind) */
       ZD_BEND_EDGE,  /* 72b: ... stronger at the edges */
       ZD_SCREEN };   /* primitives sent straight to the GS */

typedef struct { float m[64][4]; } ZdConst;              /* VU1 data memory 0..3f, the constants of a model */
typedef struct {
    uint8_t kind, base, bones, fixed4, cull, one_side, to_clip;    /* to_clip: the matrix ends in clip space, constants 3b and 3c go on to the screen;
                                                         * else it ends on the screen. base: the kind that placed the vertices; fixed4: positions in 1/16 */
    uint8_t is_float;                                    /* ZdVertF, else ZdVertI */
    uint8_t lines;                                       /* pairs, not triangles */
    uint8_t fixed;                                       /* vertices and indices are in zd_be_alloc's memory and stay as they are */
    uint8_t flat;                                        /* one colour, flat_c, instead of the lit one */
    uint8_t stays;                                       /* vertices and indices are not in that memory, but stay as they are until the frame is done */
    float flat_c[4];
    uint32_t prim, nverts, nidx, const_gen;              /* prim: as GS PRIM; const_gen changes with *k */
    float hdr[3][4];                                     /* the batch's own constants */
    const ZdConst *k;
    const float *box;                                    /* fixed ones without bones: middle and half size of all positions, as stored; or NULL */
    uint8_t bone[2];                                     /* first constant of the bone matrices */
    int16_t uv_to[2];                                    /* fixed ones: the largest texture coordinates (4096 = 1), if none is below 0; else 0. Not rounded:
                                                         * models that share a sheet would get parts of different sizes, and draws with different textures are not merged */
    uint64_t tex0, clamp, tex1, alpha, test, frame, zbuf, scissor, xyoffset, texa, fogcol, colclamp, pabe, fba;
} ZdDraw;
typedef struct { float clip[4], s, t, q, c[4], fog; } ZdOut;    /* clip: screen = xyz/w (GS pixels, before XYOFFSET) */

void zd_kick(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr);
void zd_vertex(const ZdDraw *d, const void *verts, uint32_t i, ZdOut *o);   /* what the vertex shader has to do */
extern uint32_t zd_block_version[16384];                 /* per 256 bytes of GS memory: a number made from its contents */
extern uint32_t zd_uploads;
extern const ZdConst *const zd_const;                    /* what d->k is, nearly always; if a draw is to be done later its changed rows have to be kept: */
extern uint64_t zd_const_new;                            /* a bit for each; the back end clears them */
enum { ZD_AT_LISTS, ZD_AT_UPLOAD, ZD_AT_BATCH, ZD_AT_DRAW, ZD_AT_TEXTURE, ZD_AT_PALETTE, ZD_AT_STATE, ZD_AT_UNIFORMS, ZD_AT_COPY, ZD_AT_GPU, ZD_AT_FRAME, ZD_AT_WAIT, ZD_AT_CONVERT, ZD_AT_INDICES, ZD_AT_TAGS, ZD_AT_UNPACK, ZD_AT_START, ZD_AT_GIF, ZD_AT_AGAIN, ZD_AT_CORNERS, ZD_AT_HASH, ZD_AT_FIND, ZD_AT_REPLAY, ZD_AT_AWAY, ZD_AT_N };
extern uint64_t (*zd_bench)(void);
extern volatile uint8_t zd_at;                           /* what the drawing thread is doing: read by a sampler */
extern struct ZdStats { uint32_t batches, verts, tris, unknown, upload_bytes, blocks, models, groups, recorded, refused, ahead, self, sprites, trusted, again, moving, moved, forgot, prepared, prepared_batches, used, misfit, new_batches; } zd_stats;
extern int zd_no_sent;                                   /* 1: a sheet is read as large as it is called, not as it was sent */
extern int zd_no_shiny;                                  /* 1: a shiny part is drawn strip by strip */
extern int zd_prepare_on;                                /* 0: models are written down when they are drawn for the first time, never before */
extern int zd_prepare_here;                              /* without other threads: zd_kick() prepares, up to so many batches a frame */
void zd_find_lists(uint32_t bytes);                      /* another thread, in every frame: looks for models in that much of the game's memory */
int zd_prepare(void);                                    /* the drawing thread, with nothing to do: one model of those found; 0: there is none */
int zd_prepare_waits(void);                              /* ... is there one? */
extern volatile int zd_preparing;
extern int zd_no_models;                                 /* 1: every list and every sprite is decoded each time */

/* the vertices' alphas, 128 = 1; and whether the draw changes nothing: blended by an alpha that is 0 everywhere, no depth. amax: the
 * most the texture has, 128 without one */
void zd_alphas(const ZdDraw *d, const void *verts, int *lo, int *hi);
int zd_unseen(const ZdDraw *d, int hi, int amax);

/* textures, by TEX0 */
typedef struct { uint32_t x, y, w, h, part; } ZdRect;    /* part: w and h are less than the texture's, no coordinate lies outside; 2: they are no powers of two */
ZdRect zd_tex_rect(const ZdDraw *d, const void *verts);  /* the part used: a repeating tile of a sheet, or in 2D the lines down to the last one
                                                         * the vertices reach (below may be something else) */
typedef struct { uint32_t at, n; } ZdBlocks;             /* where in GS memory something lies: from block `at` to the n-th after it, past the end to the start */
uint32_t zd_tex_version(uint64_t tex0, ZdRect r, ZdBlocks *b);     /* the same number: the same contents, without the palette; b: where they are */
uint32_t zd_state_of(ZdBlocks b);                        /* the same number: that part of the memory is as it was, and so are the versions */
uint32_t zd_palette_version(uint64_t tex0);
/* of a sheet of 8 or 4 bit in whole blocks: which blocks are not as in known[]? Their corners go to xy (the first `max`), known[] becomes what is
 * there now; returns how many. A block is 16x16 of 8 bit, 32x16 of 4 bit; known: one for each, row by row */
uint32_t zd_tex_changes(uint64_t tex0, ZdRect r, uint32_t *known, uint16_t (*xy)[2], uint32_t max);
void zd_tex_read(uint64_t tex0, ZdRect r, uint8_t *out, uint32_t stride);     /* as indices (the low half first), or RGBA8 without a palette */
uint32_t zd_palette(uint64_t tex0, uint32_t *out);       /* 16 or 256 colours, alpha as stored; returns the number */

/* the back end */
void zd_be_flip(void) __attribute__((weak));             /* a new frame starts */
extern uint8_t *zd_gsm;                                  /* its 4 MB of GS memory; in the GS's order only after zd_settle() */
void zd_settle(void);
void zd_be_check(void) __attribute__((weak));           /* a frame starts: another thread may call zd_check_ahead() */
void zd_be_yield(void) __attribute__((weak));
void zd_check_ahead(void);
void zd_check_help(int (*waiting)(void));                /* the game's thread, while it waits for the drawing */
void zd_check_none(void);                                /* ... or says that none will */
enum { ZD_SHELVES = 8, ZD_SHELF_BYTES = 2 << 20 };                                 /* models are kept on so many, and thrown away a shelf at a time */
void *zd_be_alloc(uint32_t shelf, uint32_t size);        /* memory the back end can draw from, an eighth of it for each; NULL: full */
void zd_be_alloc_reset(uint32_t shelf, int wait);        /* that shelf is free again. wait: the GPU may still read it */
int zd_be_class(int alpha) __attribute__((weak));        /* of what is the same to the back end */
uint32_t zd_be_frame(void) __attribute__((weak));        /* another number: all that was drawn before is done with */
void zd_be_run(const ZdDraw *d, const float *m, const float *v, uint32_t n) __attribute__((weak));      /* as zd_be_sprites(): n of them, matrices ZOE_SPRITE bytes apart,
                                                         * corners 96, all with the same corners of the texture; they stay where they are until the frame is done */
typedef struct { const float *m, *v; } ZdSprite;         /* a matrix (constants 1 to 4); two corners of texture, colour, position, four numbers each */
void zd_be_sprites(const ZdDraw *d, const ZdSprite *s, uint32_t n, int on) __attribute__((weak));     /* n quads (corner 0 1 2, 2 1 3), as d in all else;
                                                          * on: they follow those of the call before, nothing was drawn or sent since */
typedef struct { uint32_t bp, psm, w, h, x, y, n, first; } ZdLost;
extern ZdLost zd_lost;                                   /* the upload that came to a movie's place */
void zd_be_picture(uint32_t at, uint32_t picture, uint32_t line) __attribute__((weak));       /* from now on a texture at block `at` is that
                                                         * picture of a movie, from that line on; at = ~0: no more */
void zd_be_grab(uint32_t at, int now) __attribute__((weak));      /* the picture as it is now becomes a texture at block `at`: what ZD_BEND shows. now 0: the one before, if this one is left out. Without it that is copied in the GS's memory */
void zd_be_drain(void);                                  /* the game's thread: until all that it has sent is read (the Vita's) */
void zd_be_draw(const ZdDraw *d, const void *verts, const uint16_t *idx);   /* a list of triangles or lines (ZD_SCREEN: as prim says) */
#endif
