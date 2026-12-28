/* gxv_shaders - where the GXP programs of gxv / gxv3d come from (release builds: shaders compiled
 * on the player's Vita, no compiled GXP shipped).
 * Two implementations, chosen at build time:
 *  - a development build may link prebuilt GXP arrays instead (not part of this tree);
 *  - gxv_shaders_rt.c (release builds, no GXP array linked): our own Cg sources (gxv_shader_src.c, generated from the .cg
 *    files) compiled at the first start with the player's ur0:/data/libshacccg.suprx (or ur0:/data/external/...), the
 *    result cached on the memory card (<cache_dir>/<name>-<sha256(source) 16 hex>.gxp, written via .tmp + rename) and read
 *    from the cache on every later start (the compiler module is not even loaded then).
 * Usage: GxvShaderSet s; char err[160]; if (gxv_shaders_get(&s, "ux0:data/PS2RCC001/shaders", err, sizeof err) < 0)
 *            { gxv_shaders_fatal_screen(err, 0); exit; }   then GxvConfig.vp_gxp = s.vp; fp_gxp = s.fp; fp_opaque_gxp = s.fo;
 *        gxv3d_init(s.v3d_unlit, s.v3d_lit, s.v3d_skin, ...); gxv3d_init_skin4(s.v3d_skin4); gxv3d_init_dn(s.v3d_dn). */
#ifndef GXV_SHADERS_H
#define GXV_SHADERS_H

typedef struct GxvShaderSet {
	const void *vp, *fp, *fo;                                   /* gxv_v, gxv_f, gxv_fo */
	const void *v3d_unlit, *v3d_lit, *v3d_skin, *v3d_skin4, *v3d_dn;
} GxvShaderSet;

enum {
	GXV_SH_OK = 0,
	GXV_SH_NO_COMPILER = -1,   /* libshacccg.suprx not found / not loadable and no complete cache */
	GXV_SH_COMPILE = -2,       /* a source did not compile (diagnostic in err) */
	GXV_SH_IO = -3,            /* cache directory / file could not be written or read */
	GXV_SH_MEM = -4
};

/* fills *out (pointers stay valid for the process); err gets a one-line English message on failure */
int gxv_shaders_get(GxvShaderSet *out, const char *cache_dir, char *err, unsigned errlen);
/* runtime build only: one program from Cg source (vp: vertex program), from the cache or compiled now; NULL on failure.
 * gxv_shader_done() after the last one of a group gives the compiler's memory back */
const void *gxv_shader_one(const char *name, int vp, const char *text, unsigned len, const char *cache_dir, char *err, unsigned errlen);
void gxv_shader_done(void);
/* runtime build only (embed build: returns 0): 1 if every program came from the cache, 0 if compiled now; ms spent */
int gxv_shaders_from_cache(unsigned *ms);
/* full-screen text without GXM (sceDisplay + own 8x8 font): msg (and the fixed hint lines); waits until a button is pressed
 * or timeout_ms elapses (0 = wait for a button), then returns - the caller exits */
void gxv_shaders_fatal_screen(const char *msg, unsigned timeout_ms);
void gxv_text_screen(const char *title, const char *const *lines, unsigned n, unsigned timeout_ms);     /* the same with other words: capitals, digits, .:/-_(),!' */

#endif
