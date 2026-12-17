/* gxv3d v1.8: + GXV3D_UNLIT_DN (building day/night prelight blended on the GPU: day + night RGBA8 per vertex,
 * Gxv3dDraw.dn_balance; replaces the CPU re-bake of hle_w3d.c bake_col CF_V4_16). v1.7 API and behaviour unchanged.
 * gxv3d v1.7: + GXV3D_SKIN4 (matrix-palette skinning, up to 64 bones per draw, 4 bone indices + 4 weights
 * per vertex, bones uploaded once per atomic with gxv3d_bones), + gxv3d_draw_list (many draws per call: uniforms written as
 * one block, lights derived once per distinct light set / material). v1.6 API and behaviour unchanged.
 * gxv3d - GE-equivalent 3D path on GXM (transform/lighting/skinning on the GPU), used by the w3d backend (w3d_be_*).
 * gxv3d_init after gxv_init; gxv3d_shutdown BEFORE gxv_shutdown. frame_ring_bytes = per-frame transient memory
 * (3 x allocated; overflow -> NULL, dropped_draws++ with rc -7). Mesh handle 1 = that ring; created meshes are >= 2.
 * Shares the GXM context, frames and fences of gxv (gxv.h): call gxv3d_* only between gxv_frame_begin and
 * gxv_frame_end, on the gxv thread; gxv_draw and gxv3d_draw may be mixed (gxv3d flushes the gxv batch first).
 * Memory is GPU-visible UNCACHED: CPU writes need no flush (gxv3d_mesh_flush is a no-op kept for w3d_plat_flush). */
#ifndef GXV3D_H
#define GXV3D_H
#include <stdint.h>
#include "gxv.h"

/* raw component formats (GXM attribute fetched unnormalised; scale applied in the shader) */
enum { GXV3D_NONE = 0, GXV3D_S8, GXV3D_U8, GXV3D_S16, GXV3D_U16, GXV3D_F32 };
enum { GXV3D_UNLIT = 0, GXV3D_LIT = 1, GXV3D_SKIN = 2, GXV3D_SKIN4 = 3, GXV3D_UNLIT_DN = 4 };   /* vertex shader variant (SKIN* imply LIT) */
#define GXV3D_MAX_PALETTE 64      /* v1.7: bones per SKIN4 draw */
enum { GXV3D_TRIS = 0, GXV3D_STRIP = 1 };

typedef struct Gxv3dLayout {         /* one per distinct vertex format (W3D_FMT_UV16 / UVF / each GE vtype / W3dVC) */
	uint16_t stride;
	uint8_t pos_fmt, pos_off;        /* x, y, z */
	uint8_t uv_fmt, uv_off;          /* NONE -> uv 0 */
	uint8_t col_off;                 /* RGBA8 (R low), 0xff = none (white) */
	uint8_t nrm_fmt, nrm_off;        /* NONE for UNLIT */
	uint8_t w_fmt, w_off, w_count;   /* 0..8 weights, GE order, not normalised */
	float pos_scale;                 /* s16 1/32768, s8 1/127, f32 per caller (W3dVC: 1, model units) */
	float uv_scale;                  /* u16 1/32768, u8 1/128, f32 1 (Gxv3dDraw.uscale multiplies, then + base) */
	float nrm_scale, w_scale;        /* s8 1/127, s16 1/32768; weights u8 1/128, u16 1/32768, f32 1 */
	/* v1.7 SKIN4: 4 bone indices (u8, 0..63) at idx_off; weights = w_fmt at w_off, w_count MUST be 4 (pad unused
	 * influences with weight 0); GE semantics: p' = w_scale x sum_i w_i x (p x B[idx_i]), weights not normalised */
	uint8_t idx_off;
	/* v1.8 UNLIT_DN: col_off = day colour, col2_off = night colour (both RGBA8, R low; the hle_w3d CF_V4_16 low / high bytes) */
	uint8_t col2_off;
} Gxv3dLayout;

typedef struct Gxv3dLights {         /* per atomic (light lists differ per atomic), view space, colours 0..1 */
	float amb[3];
	int n;                           /* 0..4 directional */
	float dir[4][3], col[4][3];
} Gxv3dLights;

typedef struct Gxv3dDraw {
	float world[12];                 /* x, y, z axis rows + translation (w3d_be_world; identity allowed) */
	float ubase, vbase, uscale;      /* uv = raw*uv_scale*uscale + base */
	int light;                       /* 0 vertex colour as is; 1 building: lemis.rgb + lamb x vcol, a = vcol.a x lamb.a;
	                                    2 lit: lamb x lemis.b0/255 x amb + sum lamb x lemis.b1/255 x col x max(N.L,0)/|N|
	                                      + lemit.rgb (lemit only for light 2); no vertex colour -> white */
	uint32_t lamb, lemis, lemit;     /* W3dState colours (RGBA8, R low) */
	const Gxv3dLights *lights;       /* light 2 (and SKIN): required; copied at draw time */
	int nbones;                      /* SKIN: 1..8 */
	const float (*bones)[12];        /* copied at draw time */
	GxvState st;                     /* tex, blend, atest, zfunc (GE GEQUAL -> GXV_Z_LEQUAL, GREATER -> GXV_Z_LESS),
	                                    cull (W3dState.cull 1 back / 2 front; front = GE CCW on y-down), fog, ... */
	int variant, layout;             /* GXV3D_*, id from gxv3d_layout */
	int bone_set;                    /* v1.7 SKIN4: handle from gxv3d_bones (this frame); 0 = copy bones/nbones (<= 64) */
	float dn_balance;                /* v1.8 UNLIT_DN: vertex colour = day + (night - day) x balance (0 day .. 1 night), then
	                                    exactly as UNLIT (light 0 / building light 1) */
} Gxv3dDraw;

int gxv3d_init(const void *gxp_unlit_v, const void *gxp_lit_v, const void *gxp_skin_v, unsigned frame_ring_bytes);
void gxv3d_shutdown(void);
int gxv3d_layout(const Gxv3dLayout *l);                     /* -> id >= 0 (cached vertex programs) */

/* Persistent GPU memory ("mesh" = one block; the w3d vertex cache is ONE big mesh, addressed by byte offset) */
int gxv3d_mesh_create(unsigned bytes);                      /* -> handle > 0 */
void *gxv3d_mesh_map(int mesh);                             /* CPU pointer, valid for the mesh's life */
void gxv3d_mesh_flush(int mesh, unsigned byte_off, unsigned bytes);   /* no-op (uncached), = w3d_plat_flush */
void gxv3d_mesh_destroy(int mesh);                          /* deferred until the GPU is done with it */
/* Reuse protection for sub-ranges of a mesh is the caller's (w3d epoch): a range drawn in gxv_epoch() E may be
 * rewritten once gxv_gpu_done_epoch() > E (both in gxv.h). */

/* Per-frame transient GPU memory (w3d_be_alloc, copies of CPU-clipped tris, u16 indices): valid until the frame's
 * GPU work is done; returns CPU pointer and the (mesh, byte_off) to draw from. */
void *gxv3d_frame_alloc(unsigned bytes, int *mesh, unsigned *byte_off);

void gxv3d_set_camera(const float proj[16], float fog1, float fog2);   /* per camera; may change mid-frame */
int gxv3d_draw(int mesh, unsigned byte_off, unsigned first_vertex, unsigned count, int prim, const Gxv3dDraw *d);
int gxv3d_draw_indexed(int mesh, unsigned byte_off, int idx_mesh, unsigned idx_byte_off, unsigned n, int prim,
	const Gxv3dDraw *d);

/* ---- v1.7 */
int gxv3d_init_skin4(const void *gxp_skin4_v);              /* after gxv3d_init; enables GXV3D_SKIN4 */
int gxv3d_init_dn(const void *gxp_unlit_dn_v);              /* v1.8: after gxv3d_init; enables GXV3D_UNLIT_DN */
/* bone palette for SKIN4 draws of this frame (copied into the frame ring once; reuse the handle for every group of the
 * atomic): m[b] as Gxv3dDraw.bones (3 axis rows + translation), n <= 64; returns handle > 0, < 0 on error */
int gxv3d_bones(const float (*m)[12], unsigned n);
typedef struct Gxv3dItem {
	int mesh; unsigned byte_off, first_vertex;   /* vertices (as gxv3d_draw) */
	int idx_mesh; unsigned idx_byte_off;         /* idx_mesh 0 = non-indexed */
	unsigned count; int prim;                    /* vertices or indices */
	const Gxv3dDraw *d;
} Gxv3dItem;
/* draws n items in order (same results as calling gxv3d_draw / gxv3d_draw_indexed per item, less CPU per draw);
 * returns the number of items drawn; failed items are counted in GxvStats.dropped_draws */
int gxv3d_draw_list(const Gxv3dItem *items, unsigned n);

#endif
