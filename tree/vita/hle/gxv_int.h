/* gxv internal API shared with gxv3d.c (same GXM context, frames, fences, fragment programs). Not for the game glue. */
#ifndef GXV_INT_H
#define GXV_INT_H
#include <stdint.h>
#include <psp2/gxm.h>
#include "gxv.h"

SceGxmContext *gxvi_ctx(void);
SceGxmShaderPatcher *gxvi_patcher(void);
int gxvi_in_frame(void);
void gxvi_forget(void);                                /* the context was used without gxv: its next batch sets everything again */
int gxvi_flush(void);                                  /* submit the pending gxv batch */
void gxvi_set_vp(SceGxmVertexProgram *vp);             /* gxv re-binds its own program before its next batch */
/* fragment program (gxv_f, blend/colour mask from s, linked against vertex program vgxp; vpi = cache slot 0..7: 0 gxv_v,
 * 1 + variant for gxv3d), depth/cull/z-write, alpha-test/fog uniforms, texture s->tex (marked used this frame) */
int gxvi_apply(const GxvState *s, unsigned vpi, const void *vgxp);
int gxvi_tex(int h, SceGxmTexture *t);                 /* a texture's GXM description; it counts as used in this frame */
int gxvi_depth_tex(SceGxmTexture *t);                  /* the frame's depth, for a scene after gxv_rt_begin (needs gxv_rt_keep_depth) */
const uint16_t *gxvi_seq_idx(void);                    /* 0..65535 */
void *gxvi_arena_base(void);                           /* per-frame vertex arena (3 slices) */
void *gxvi_frame_alloc(unsigned bytes, unsigned *off); /* 16-aligned, this frame's slice; off from the arena base */
void gxvi_drop(int rc);
void gxvi_count(unsigned draws, unsigned verts, unsigned gxm_draws, unsigned us);
void gxvi_error(int rc);

#endif
