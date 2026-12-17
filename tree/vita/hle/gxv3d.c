/* gxv3d implementation: GE-equivalent 3D on GXM - transform, lighting, skinning (8-slot and 64-bone palette) and fog in
 * vertex shaders, day/night vertex colour blend, fragment side = gxv's programs through gxv's state (gxv_int.h).
 * Semantics = the PS2RC host GE model (hle_w3d_host.c: ge_xform, load, light_c, lit_colour, fog).
 * Mesh memory: one memblock per gxv3d_mesh_create (GPU mapped, uncached), destroy deferred until the GPU is done.
 * Frame memory: own ring of 3 x frame_ring_bytes; slice = gxv_epoch() % 3 (gxv_frame_begin already waited for
 * frame F-2, so the slice last used by F-3 is free). Mesh handle 1 = the frame ring; meshes start at 2. */
#include "gxv3d.h"
#include "gxv_int.h"
#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/processmgr.h>
#include <string.h>

#define MAXMESH 256
#define MAXLAY 64
#define MAXDEF 256
#define RING 1
#define AL(x, a) (((x) + ((a) - 1)) & ~((a) - 1))

typedef struct { SceUID uid; void *base; unsigned size; unsigned last_epoch; int live; } Mesh;
typedef struct {
	const SceGxmProgram *gxp;
	SceGxmShaderPatcherId id;
	const SceGxmProgramParameter *a_pos, *a_col, *a_uv, *a_nrm, *a_w0, *a_w1;
	const SceGxmProgramParameter *u_mvp, *u_sc, *u_fogv, *u_uv, *u_cmul, *u_cadd, *u_nrm, *u_ldir, *u_lcol, *u_bone;
	const SceGxmProgramParameter *a_idx, *a_w;                       /* v1.7 SKIN4 */
	const SceGxmProgramParameter *a_col2;                            /* v1.8 UNLIT_DN */
	int o_mvp, o_sc, o_fogv, o_uv, o_cmul, o_cadd, o_nrm, o_ldir, o_lcol, o_bone;   /* v1.7: default UB offsets (floats), -1 none */
	int bone_cont;                                                   /* v1.7: container index of uBone */
} Prog;

static struct {
	int init;
	Prog pg[5];
	struct { Gxv3dLayout l; SceGxmVertexProgram *vp[5]; } lay[MAXLAY];
	int skin4;   /* v1.7: program 3 registered */
	int dn;      /* v1.8: program 4 registered */
	struct { Gxv3dLights L; int hasL; uint32_t lamb, lemis, lemit; int light; float cadd[4], ldir[16], lcol[16]; int valid; } lc;   /* v1.7 */
	int nlay;
	Mesh mesh[MAXMESH];
	struct { SceUID uid; void *base; unsigned epoch; } def[MAXDEF];
	int ndef;
	unsigned ring_bytes, ring_off, ring_end, ring_epoch;
	int ring_valid;
	float proj[16], fog1, fog2;
} D;

static SceUInt64 now_us(void) { return sceKernelGetProcessTimeWide(); }
static const void *mesh_base_ring(unsigned off);   /* v1.7 */

static int mem_alloc(unsigned size, SceUID *uid, void **base)
{
	size = AL(size, 4096);
	SceUID u = sceKernelAllocMemBlock("gxv3d", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, NULL);
	if (u < 0) return u;
	void *b = NULL;
	int r = sceKernelGetMemBlockBase(u, &b);
	if (r >= 0) r = sceGxmMapMemory(b, size, SCE_GXM_MEMORY_ATTRIB_READ);
	if (r < 0) { sceKernelFreeMemBlock(u); return r; }
	*uid = u; *base = b;
	return (int)size;
}
static void mem_free(SceUID uid, void *base)
{
	if (uid < 0 || !base) return;
	sceGxmUnmapMemory(base);
	sceKernelFreeMemBlock(uid);
}
static void free_deferred(int all)
{
	unsigned done = gxv_gpu_done_epoch();
	int k = 0;
	for (int i = 0; i < D.ndef; i++) {
		if (all || D.def[i].epoch < done) mem_free(D.def[i].uid, D.def[i].base);
		else D.def[k++] = D.def[i];
	}
	D.ndef = k;
}

static int prog_init(Prog *p, const void *gxp, int variant)
{
	p->gxp = gxp;
	int r = sceGxmProgramCheck(p->gxp);
	if (r < 0) return r;
	r = sceGxmShaderPatcherRegisterProgram(gxvi_patcher(), p->gxp, &p->id);
	if (r < 0) return r;
#define F(n) sceGxmProgramFindParameterByName(p->gxp, n)
	p->a_pos = F("aPos"); p->a_uv = F("aUV");
	p->u_mvp = F("uMvp"); p->u_sc = F("uSc"); p->u_fogv = F("uFogv"); p->u_uv = F("uUv"); p->u_cadd = F("uCAdd");
	if (!p->a_pos || !p->a_uv || !p->u_mvp || !p->u_sc || !p->u_fogv || !p->u_uv || !p->u_cadd) return -20 - variant;
	if (variant == GXV3D_UNLIT || variant == GXV3D_UNLIT_DN) {
		p->a_col = F("aCol"); p->u_cmul = F("uCMul");
		if (!p->a_col || !p->u_cmul) return -23;
		if (variant == GXV3D_UNLIT_DN) { p->a_col2 = F("aCol2"); if (!p->a_col2) return -27; }
	} else {
		p->a_nrm = F("aNrm"); p->u_nrm = F("uNrm"); p->u_ldir = F("uLDir"); p->u_lcol = F("uLCol");
		if (!p->a_nrm || !p->u_nrm || !p->u_ldir || !p->u_lcol) return -24;
		if (variant == GXV3D_SKIN) {
			p->a_w0 = F("aW0"); p->a_w1 = F("aW1"); p->u_bone = F("uBone");
			if (!p->a_w0 || !p->a_w1 || !p->u_bone) return -25;
		}
		if (variant == GXV3D_SKIN4) {
			p->a_idx = F("aIdx"); p->a_w = F("aW"); p->u_bone = F("uBone");
			if (!p->a_idx || !p->a_w || !p->u_bone) return -26;
		}
	}
#undef F
	/* v1.7: offsets of the default-uniform-buffer parameters for block writes */
#define O(q) ((q) && sceGxmProgramParameterGetContainerIndex(q) == SCE_GXM_MAX_UNIFORM_BUFFERS /* default buffer = container 14 */ ? \
	(int)sceGxmProgramParameterGetResourceIndex(q) : -1)
	p->o_mvp = O(p->u_mvp); p->o_sc = O(p->u_sc); p->o_fogv = O(p->u_fogv); p->o_uv = O(p->u_uv); p->o_cmul = O(p->u_cmul);
	p->o_cadd = O(p->u_cadd); p->o_nrm = O(p->u_nrm); p->o_ldir = O(p->u_ldir); p->o_lcol = O(p->u_lcol); p->o_bone = O(p->u_bone);
#undef O
	p->bone_cont = p->u_bone ? (int)sceGxmProgramParameterGetContainerIndex(p->u_bone) : -1;
	return 0;
}

int gxv3d_init_skin4(const void *g)
{
	if (!D.init || !g || D.skin4) return -1;
	int r = prog_init(&D.pg[GXV3D_SKIN4], g, GXV3D_SKIN4);
	if (r < 0) { if (D.pg[GXV3D_SKIN4].id) sceGxmShaderPatcherUnregisterProgram(gxvi_patcher(), D.pg[GXV3D_SKIN4].id); memset(&D.pg[GXV3D_SKIN4], 0, sizeof D.pg[0]); return r; }
	D.skin4 = 1;
	return 0;
}

int gxv3d_init_dn(const void *g)
{
	if (!D.init || !g || D.dn) return -1;
	int r = prog_init(&D.pg[GXV3D_UNLIT_DN], g, GXV3D_UNLIT_DN);
	if (r < 0) { if (D.pg[GXV3D_UNLIT_DN].id) sceGxmShaderPatcherUnregisterProgram(gxvi_patcher(), D.pg[GXV3D_UNLIT_DN].id); memset(&D.pg[GXV3D_UNLIT_DN], 0, sizeof D.pg[0]); return r; }
	D.dn = 1;
	return 0;
}

int gxv3d_init(const void *gu, const void *gl, const void *gs, unsigned frame_ring_bytes)
{
	if (D.init || !gu || !gl || !gs || !gxvi_patcher()) return -1;
	memset(&D, 0, sizeof D);
	for (int i = 0; i < MAXMESH; i++) D.mesh[i].uid = -1;
	const void *g[3] = {gu, gl, gs};
	for (int v = 0; v < 3; v++) {
		int r = prog_init(&D.pg[v], g[v], v);
		if (r < 0) { gxv3d_shutdown(); return r; }
	}
	D.ring_bytes = AL(frame_ring_bytes ? frame_ring_bytes : (2u << 20), 4096);
	Mesh *m = &D.mesh[RING];
	int r = mem_alloc(3 * D.ring_bytes, &m->uid, &m->base);
	if (r < 0) { gxv3d_shutdown(); return r; }
	m->size = (unsigned)r; m->live = 1;
	for (int i = 0; i < 16; i++) D.proj[i] = (i % 5) ? 0.f : 1.f;
	D.init = 1;
	return 0;
}

void gxv3d_shutdown(void)
{
	SceGxmShaderPatcher *pt = gxvi_patcher();
	if (gxvi_ctx()) sceGxmFinish(gxvi_ctx());
	for (int i = 0; i < D.nlay; i++)
		for (int v = 0; v < 5; v++) if (D.lay[i].vp[v] && pt) sceGxmShaderPatcherReleaseVertexProgram(pt, D.lay[i].vp[v]);
	for (int v = 0; v < 5; v++) if (D.pg[v].id && pt) sceGxmShaderPatcherUnregisterProgram(pt, D.pg[v].id);
	free_deferred(1);
	for (int i = 1; i < MAXMESH; i++) if (D.mesh[i].live) mem_free(D.mesh[i].uid, D.mesh[i].base);
	memset(&D, 0, sizeof D);
}

int gxv3d_layout(const Gxv3dLayout *l)
{
	if (!D.init || !l || !l->stride || l->pos_fmt == GXV3D_NONE) return -1;
	for (int i = 0; i < D.nlay; i++) if (!memcmp(&D.lay[i].l, l, sizeof *l)) return i;
	if (D.nlay >= MAXLAY) return -2;
	memset(&D.lay[D.nlay], 0, sizeof D.lay[0]);
	D.lay[D.nlay].l = *l;
	return D.nlay++;
}

static const uint8_t AF[6] = {SCE_GXM_ATTRIBUTE_FORMAT_U8, SCE_GXM_ATTRIBUTE_FORMAT_S8, SCE_GXM_ATTRIBUTE_FORMAT_U8,
	SCE_GXM_ATTRIBUTE_FORMAT_S16, SCE_GXM_ATTRIBUTE_FORMAT_U16, SCE_GXM_ATTRIBUTE_FORMAT_F32};
static const uint8_t AS[6] = {1, 1, 1, 2, 2, 4};

static void attr(SceGxmVertexAttribute *a, const SceGxmProgramParameter *p, unsigned off, int fmt, unsigned n)
{
	memset(a, 0, sizeof *a);
	a->streamIndex = 0;
	a->offset = (uint16_t)off;
	a->format = AF[fmt];
	a->componentCount = (uint8_t)n;
	a->regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(p);
}

static SceGxmVertexProgram *get_vp(int li, int v)
{
	if (D.lay[li].vp[v]) return D.lay[li].vp[v];
	const Gxv3dLayout *l = &D.lay[li].l;
	const Prog *p = &D.pg[v];
	SceGxmVertexAttribute va[6];
	unsigned na = 0;
	attr(&va[na++], p->a_pos, l->pos_off, l->pos_fmt, 3);
	if (l->uv_fmt) attr(&va[na++], p->a_uv, l->uv_off, l->uv_fmt, 2);
	else attr(&va[na++], p->a_uv, 0, GXV3D_U8, 1);                        /* scale 0 in the uniform -> uv 0 */
	if (v == GXV3D_UNLIT) {
		if (l->col_off != 0xFF) { attr(&va[na], p->a_col, l->col_off, GXV3D_U8, 4); va[na++].format = SCE_GXM_ATTRIBUTE_FORMAT_U8N; }
		else { attr(&va[na], p->a_col, 0, GXV3D_U8, 1); va[na++].format = SCE_GXM_ATTRIBUTE_FORMAT_U8N; }   /* cmul 0 */
	} else if (v == GXV3D_UNLIT_DN) {                                      /* v1.8: day + night RGBA8 */
		attr(&va[na], p->a_col, l->col_off, GXV3D_U8, 4); va[na++].format = SCE_GXM_ATTRIBUTE_FORMAT_U8N;
		attr(&va[na], p->a_col2, l->col2_off, GXV3D_U8, 4); va[na++].format = SCE_GXM_ATTRIBUTE_FORMAT_U8N;
	} else {
		if (l->nrm_fmt) attr(&va[na++], p->a_nrm, l->nrm_off, l->nrm_fmt, 3);
		else attr(&va[na++], p->a_nrm, 0, GXV3D_U8, 1);                    /* nrm scale 0, + (0, 0, 1) */
		if (v == GXV3D_SKIN) {
			unsigned wc = l->w_count ? l->w_count : 1, wf = l->w_fmt ? l->w_fmt : GXV3D_U8;
			attr(&va[na++], p->a_w0, l->w_off, (int)wf, wc > 4 ? 4 : wc);
			if (wc > 4) attr(&va[na++], p->a_w1, l->w_off + 4u * AS[wf], (int)wf, wc - 4);
			else attr(&va[na++], p->a_w1, l->w_off, (int)wf, 1);           /* bones 4..7 are zero */
		}
		if (v == GXV3D_SKIN4) {                                            /* v1.7: 4 u8 indices + 4 weights */
			attr(&va[na++], p->a_idx, l->idx_off, GXV3D_U8, 4);
			attr(&va[na++], p->a_w, l->w_off, (int)(l->w_fmt ? l->w_fmt : GXV3D_U8), 4);
		}
	}
	SceGxmVertexStream vs = {l->stride, SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
	SceGxmVertexProgram *vp = NULL;
	int r = sceGxmShaderPatcherCreateVertexProgram(gxvi_patcher(), p->id, va, na, &vs, 1, &vp);
	if (r < 0) { gxvi_error(r); return NULL; }
	D.lay[li].vp[v] = vp;
	return vp;
}

int gxv3d_mesh_create(unsigned bytes)
{
	if (!D.init || !bytes) return -1;
	free_deferred(0);
	for (int i = 2; i < MAXMESH; i++)
		if (!D.mesh[i].live) {
			Mesh *m = &D.mesh[i];
			int r = mem_alloc(bytes, &m->uid, &m->base);
			if (r < 0) { m->uid = -1; m->base = NULL; return r; }
			m->size = (unsigned)r; m->live = 1; m->last_epoch = ~0u;
			return i;
		}
	return -4;
}
void *gxv3d_mesh_map(int h) { return (h >= 2 && h < MAXMESH && D.mesh[h].live) ? D.mesh[h].base : NULL; }
void gxv3d_mesh_flush(int h, unsigned off, unsigned bytes) { (void)h; (void)off; (void)bytes; }
void gxv3d_mesh_destroy(int h)
{
	if (h < 2 || h >= MAXMESH || !D.mesh[h].live) return;
	Mesh *m = &D.mesh[h];
	if (m->last_epoch != ~0u && m->last_epoch >= gxv_gpu_done_epoch()) {
		if (D.ndef < MAXDEF) { D.def[D.ndef].uid = m->uid; D.def[D.ndef].base = m->base; D.def[D.ndef++].epoch = m->last_epoch; }
		else { sceGxmFinish(gxvi_ctx()); mem_free(m->uid, m->base); }
	} else mem_free(m->uid, m->base);
	memset(m, 0, sizeof *m);
	m->uid = -1;
}

void *gxv3d_frame_alloc(unsigned bytes, int *mesh, unsigned *off)
{
	if (!D.init || !gxvi_in_frame() || !bytes || !mesh || !off) return NULL;
	unsigned e = gxv_epoch();
	if (!D.ring_valid || e != D.ring_epoch) {
		D.ring_epoch = e; D.ring_valid = 1;
		D.ring_off = (e % 3) * D.ring_bytes;
		D.ring_end = D.ring_off + D.ring_bytes;
	}
	unsigned o = AL(D.ring_off, 16);
	if (o + bytes > D.ring_end || o + bytes < o) { gxvi_drop(-7); return NULL; }
	D.ring_off = o + bytes;
	D.mesh[RING].last_epoch = e;
	*mesh = RING;
	*off = o;
	return (uint8_t *)D.mesh[RING].base + o;
}

void gxv3d_set_camera(const float proj[16], float fog1, float fog2)
{
	if (proj) memcpy(D.proj, proj, sizeof D.proj);
	D.fog1 = fog1; D.fog2 = fog2;
}

static void col4(uint32_t c, float o[4])
{
	for (int i = 0; i < 4; i++) o[i] = (float)(c >> (8 * i) & 0xFF) / 255.f;
}

/* uniforms for one draw (hle_w3d_host.c semantics; see the shader headers) */
static int set_uniforms(const Gxv3dDraw *d, const Gxv3dLayout *l, int v)
{
	const Prog *p = &D.pg[v];
	const float *w = d->world;
	float wm[16] = {w[0], w[1], w[2], 0, w[3], w[4], w[5], 0, w[6], w[7], w[8], 0, w[9], w[10], w[11], 1};
	float mvp[16];
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++)
			mvp[4 * r + c] = wm[4 * r] * D.proj[c] + wm[4 * r + 1] * D.proj[4 + c] + wm[4 * r + 2] * D.proj[8 + c] +
				wm[4 * r + 3] * D.proj[12 + c];
	float sc[4] = {l->pos_scale, l->nrm_fmt ? l->nrm_scale : 0.f, l->nrm_fmt ? 0.f : 1.f, 0.f};
	float fogv[4] = {0, 0, 0, 1};
	if (d->st.fog) {
		fogv[0] = D.fog2 * w[2]; fogv[1] = D.fog2 * w[5]; fogv[2] = D.fog2 * w[8]; fogv[3] = D.fog2 * (w[11] + D.fog1);
	}
	float us = l->uv_fmt ? l->uv_scale * d->uscale : 0.f;
	float uv[4] = {us, us, l->uv_fmt ? d->ubase : 0.f, l->uv_fmt ? d->vbase : 0.f};
	float lamb[4], lemis[4], lemit[4];
	col4(d->lamb, lamb); col4(d->lemis, lemis); col4(d->lemit, lemit);
	void *ub;
	int r = sceGxmReserveVertexDefaultUniformBuffer(gxvi_ctx(), &ub);
	if (r >= 0) r = sceGxmSetUniformDataF(ub, p->u_mvp, 0, 16, mvp);
	if (r >= 0) r = sceGxmSetUniformDataF(ub, p->u_sc, 0, 4, sc);
	if (r >= 0) r = sceGxmSetUniformDataF(ub, p->u_fogv, 0, 4, fogv);
	if (r >= 0) r = sceGxmSetUniformDataF(ub, p->u_uv, 0, 4, uv);
	if (r < 0) return r;
	if (v == GXV3D_UNLIT) {
		float cmul[4] = {1, 1, 1, 1}, cadd[4] = {0, 0, 0, 0};
		int has_col = l->col_off != 0xFF;
		if (d->light == 1) {          /* building: lemis.rgb + lamb x vcol, a = vcol.a x lamb.a */
			if (has_col) { memcpy(cmul, lamb, sizeof cmul); cadd[0] = lemis[0]; cadd[1] = lemis[1]; cadd[2] = lemis[2]; }
			else { cmul[0] = cmul[1] = cmul[2] = cmul[3] = 0; for (int i = 0; i < 3; i++) cadd[i] = lemis[i] + lamb[i]; cadd[3] = lamb[3]; }
		} else if (!has_col) { cmul[0] = cmul[1] = cmul[2] = cmul[3] = 0; cadd[0] = cadd[1] = cadd[2] = cadd[3] = 1; }
		r = sceGxmSetUniformDataF(ub, p->u_cmul, 0, 4, cmul);
		if (r >= 0) r = sceGxmSetUniformDataF(ub, p->u_cadd, 0, 4, cadd);
		return r;
	}
	float nrm[12] = {w[0], w[3], w[6], 0, w[1], w[4], w[7], 0, w[2], w[5], w[8], 0};
	float cadd[4] = {1, 1, 1, 1}, ldir[16], lcol[16];
	memset(ldir, 0, sizeof ldir); memset(lcol, 0, sizeof lcol);
	if (d->light == 2 && d->lights) {   /* MAC = lamb x lemis.b0/255, MDC = lamb x lemis.b1/255 */
		const Gxv3dLights *L = d->lights;
		float sa = (float)(d->lemis & 0xFF) / 255.f, sd = (float)(d->lemis >> 8 & 0xFF) / 255.f;
		for (int c = 0; c < 3; c++) cadd[c] = lemit[c] + lamb[c] * sa * L->amb[c];
		cadd[3] = lamb[3];
		int n = L->n < 0 ? 0 : L->n > 4 ? 4 : L->n;
		for (int i = 0; i < n; i++)
			for (int c = 0; c < 3; c++) { ldir[4 * i + c] = L->dir[i][c]; lcol[4 * i + c] = lamb[c] * sd * L->col[i][c]; }
	}
	r = sceGxmSetUniformDataF(ub, p->u_cadd, 0, 4, cadd);
	if (r >= 0) r = sceGxmSetUniformDataF(ub, p->u_nrm, 0, 12, nrm);
	if (r >= 0) r = sceGxmSetUniformDataF(ub, p->u_ldir, 0, 16, ldir);
	if (r >= 0) r = sceGxmSetUniformDataF(ub, p->u_lcol, 0, 16, lcol);
	if (r < 0 || v != GXV3D_SKIN) return r;
	float bone[96];
	memset(bone, 0, sizeof bone);
	int nb = d->nbones < (int)l->w_count ? d->nbones : (int)l->w_count;
	if (nb > 8) nb = 8;
	for (int b = 0; b < nb && d->bones; b++)
		for (int c = 0; c < 3; c++) {
			const float *B = d->bones[b];
			float *o = &bone[4 * (3 * b + c)];
			o[0] = B[c] * l->w_scale; o[1] = B[3 + c] * l->w_scale; o[2] = B[6 + c] * l->w_scale; o[3] = B[9 + c] * l->w_scale;
		}
	return sceGxmSetUniformDataF(ub, p->u_bone, 0, 96, bone);
}

/* ---- v1.7: block uniform writes (default uniform buffer offsets), light cache, SKIN4 palette */
static void put(float *ub, int o, const float *v, unsigned n) { if (o >= 0) memcpy(ub + o, v, n * sizeof(float)); }

static void lights_derive(const Gxv3dDraw *d, const float lamb[4], const float lemit[4])
{
	int hasL = d->lights != NULL;   /* keyed by the light set's CONTENT (callers reuse one struct per atomic) */
	if (D.lc.valid && D.lc.hasL == hasL && (!hasL || !memcmp(&D.lc.L, d->lights, sizeof D.lc.L)) && D.lc.lamb == d->lamb &&
		D.lc.lemis == d->lemis && D.lc.lemit == d->lemit && D.lc.light == d->light) return;
	float *cadd = D.lc.cadd, *ldir = D.lc.ldir, *lcol = D.lc.lcol;
	cadd[0] = cadd[1] = cadd[2] = cadd[3] = 1;
	memset(ldir, 0, sizeof D.lc.ldir); memset(lcol, 0, sizeof D.lc.lcol);
	if (d->light == 2 && d->lights) {   /* as set_uniforms */
		const Gxv3dLights *L = d->lights;
		float sa = (float)(d->lemis & 0xFF) / 255.f, sd = (float)(d->lemis >> 8 & 0xFF) / 255.f;
		for (int c = 0; c < 3; c++) cadd[c] = lemit[c] + lamb[c] * sa * L->amb[c];
		cadd[3] = lamb[3];
		int n = L->n < 0 ? 0 : L->n > 4 ? 4 : L->n;
		for (int i = 0; i < n; i++)
			for (int c = 0; c < 3; c++) { ldir[4 * i + c] = L->dir[i][c]; lcol[4 * i + c] = lamb[c] * sd * L->col[i][c]; }
	}
	D.lc.hasL = hasL; if (hasL) D.lc.L = *d->lights; D.lc.lamb = d->lamb; D.lc.lemis = d->lemis; D.lc.lemit = d->lemit; D.lc.light = d->light; D.lc.valid = 1;
}

static void bone_block(float *o, const float (*m)[12], unsigned n)
{
	for (unsigned b = 0; b < n; b++)
		for (int c = 0; c < 3; c++) {
			const float *B = m[b];
			float *q = &o[4 * (3 * b + c)];
			q[0] = B[c]; q[1] = B[3 + c]; q[2] = B[6 + c]; q[3] = B[9 + c];
		}
}

int gxv3d_bones(const float (*m)[12], unsigned n)
{
	if (!D.init || !m || !n || n > GXV3D_MAX_PALETTE) return -1;
	int rm;
	unsigned off;
	unsigned na = D.pg[GXV3D_SKIN4].o_bone >= 0 ? GXV3D_MAX_PALETTE : n;   /* default-buffer copy reads the full palette */
	float *o = gxv3d_frame_alloc(na * 48u, &rm, &off);
	if (!o) return -7;
	if (na > n) memset(o + 12u * n, 0, (na - n) * 48u);
	bone_block(o, m, n);
	return (int)(off / 16u) + 1;
}

/* same values as set_uniforms (variants 0..2) plus SKIN4; written with memcpy at the parameter offsets */
static int set_uniforms7(const Gxv3dDraw *d, const Gxv3dLayout *l, int v)
{
	const Prog *p = &D.pg[v];
	const float *w = d->world;
	const float *P = D.proj;
	float mvp[16];
	for (int r = 0; r < 3; r++)
		for (int c = 0; c < 4; c++) mvp[4 * r + c] = w[3 * r] * P[c] + w[3 * r + 1] * P[4 + c] + w[3 * r + 2] * P[8 + c];
	for (int c = 0; c < 4; c++) mvp[12 + c] = w[9] * P[c] + w[10] * P[4 + c] + w[11] * P[8 + c] + P[12 + c];
	float sc[4] = {l->pos_scale, l->nrm_fmt ? l->nrm_scale : 0.f, l->nrm_fmt ? 0.f : 1.f,
		v == GXV3D_SKIN4 ? l->w_scale : v == GXV3D_UNLIT_DN ? d->dn_balance : 0.f};   /* v1.8: balance in uSc.w */
	float fogv[4] = {0, 0, 0, 1};
	if (d->st.fog) { fogv[0] = D.fog2 * w[2]; fogv[1] = D.fog2 * w[5]; fogv[2] = D.fog2 * w[8]; fogv[3] = D.fog2 * (w[11] + D.fog1); }
	float us = l->uv_fmt ? l->uv_scale * d->uscale : 0.f;
	float uv[4] = {us, us, l->uv_fmt ? d->ubase : 0.f, l->uv_fmt ? d->vbase : 0.f};
	float lamb[4], lemis[4], lemit[4];
	col4(d->lamb, lamb); col4(d->lemis, lemis); col4(d->lemit, lemit);
	const void *bones_gpu = NULL;
	if (v == GXV3D_SKIN4) {                                   /* palette: handle of this frame, or a copy now */
		if (d->bone_set > 0) bones_gpu = mesh_base_ring((unsigned)(d->bone_set - 1) * 16u);
		else if (d->bones && d->nbones > 0 && d->nbones <= GXV3D_MAX_PALETTE) {
			int h = gxv3d_bones(d->bones, (unsigned)d->nbones);
			if (h > 0) bones_gpu = mesh_base_ring((unsigned)(h - 1) * 16u);
		}
		if (!bones_gpu) return -9;
	}
	void *ubv;
	int r = sceGxmReserveVertexDefaultUniformBuffer(gxvi_ctx(), &ubv);
	if (r < 0) return r;
	float *ub = ubv;
	put(ub, p->o_mvp, mvp, 16); put(ub, p->o_sc, sc, 4); put(ub, p->o_fogv, fogv, 4); put(ub, p->o_uv, uv, 4);
	if (v == GXV3D_UNLIT || v == GXV3D_UNLIT_DN) {
		float cmul[4] = {1, 1, 1, 1}, cadd[4] = {0, 0, 0, 0};
		int has_col = l->col_off != 0xFF;
		if (d->light == 1) {
			if (has_col) { memcpy(cmul, lamb, sizeof cmul); cadd[0] = lemis[0]; cadd[1] = lemis[1]; cadd[2] = lemis[2]; }
			else { cmul[0] = cmul[1] = cmul[2] = cmul[3] = 0; for (int i = 0; i < 3; i++) cadd[i] = lemis[i] + lamb[i]; cadd[3] = lamb[3]; }
		} else if (!has_col) { cmul[0] = cmul[1] = cmul[2] = cmul[3] = 0; cadd[0] = cadd[1] = cadd[2] = cadd[3] = 1; }
		put(ub, p->o_cmul, cmul, 4); put(ub, p->o_cadd, cadd, 4);
		return 0;
	}
	float nrm[12] = {w[0], w[3], w[6], 0, w[1], w[4], w[7], 0, w[2], w[5], w[8], 0};
	lights_derive(d, lamb, lemit);
	put(ub, p->o_cadd, D.lc.cadd, 4); put(ub, p->o_nrm, nrm, 12); put(ub, p->o_ldir, D.lc.ldir, 16); put(ub, p->o_lcol, D.lc.lcol, 16);
	if (v == GXV3D_SKIN) {
		float bone[96];
		memset(bone, 0, sizeof bone);
		int nb = d->nbones < (int)l->w_count ? d->nbones : (int)l->w_count;
		if (nb > 8) nb = 8;
		for (int b = 0; b < nb && d->bones; b++)
			for (int c = 0; c < 3; c++) {
				const float *B = d->bones[b];
				float *o = &bone[4 * (3 * b + c)];
				o[0] = B[c] * l->w_scale; o[1] = B[3 + c] * l->w_scale; o[2] = B[6 + c] * l->w_scale; o[3] = B[9 + c] * l->w_scale;
			}
		put(ub, p->o_bone, bone, 96);
	} else if (v == GXV3D_SKIN4) {
		if (p->o_bone >= 0) {                                  /* compiler kept uBone in the default buffer: copy */
			put(ub, p->o_bone, bones_gpu, GXV3D_MAX_PALETTE * 12u);
		} else {
			r = sceGxmSetVertexUniformBuffer(gxvi_ctx(), (unsigned)p->bone_cont, bones_gpu);
			if (r < 0) return r;
		}
	}
	return 0;
}

static void *mesh_base(int h)
{
	return (h >= 1 && h < MAXMESH && D.mesh[h].live) ? D.mesh[h].base : NULL;
}

static int draw(int mesh, unsigned byte_off, unsigned first, unsigned count, int prim, const Gxv3dDraw *d,
	const uint16_t *idx, int idx_mesh, int fast)
{
	if (!D.init || !gxvi_in_frame() || !d || !count || count > 65535 || d->layout < 0 || d->layout >= D.nlay ||
		d->variant < 0 || d->variant > 4 || (d->variant == 3 && !D.skin4) || (d->variant == 4 && !D.dn) ||
		(prim != GXV3D_TRIS && prim != GXV3D_STRIP)) { gxvi_drop(-1); return -1; }
	if (d->variant == GXV3D_UNLIT_DN && (D.lay[d->layout].l.col_off == 0xFF || D.lay[d->layout].l.col2_off == 0xFF)) { gxvi_drop(-10); return -10; }
	if (d->variant == GXV3D_SKIN4 && D.lay[d->layout].l.w_count != 4) { gxvi_drop(-9); return -9; }
	uint8_t *base = mesh_base(mesh);
	if (!base) { gxvi_drop(-1); return -1; }
	SceUInt64 t0 = now_us();
	const Gxv3dLayout *l = &D.lay[d->layout].l;
	int r = gxvi_flush();
	if (r < 0) return r;
	SceGxmVertexProgram *vp = get_vp(d->layout, d->variant);
	if (!vp) { gxvi_drop(-8); return -8; }
	gxvi_set_vp(vp);
	r = gxvi_apply(&d->st, 1u + (unsigned)d->variant, D.pg[d->variant].gxp);
	if (r < 0) return r;
	r = (fast || d->variant >= GXV3D_SKIN4) ? set_uniforms7(d, l, d->variant) : set_uniforms(d, l, d->variant);
	if (r >= 0) r = sceGxmSetVertexStream(gxvi_ctx(), 0, base + byte_off + (size_t)first * l->stride);
	if (r >= 0) r = sceGxmDraw(gxvi_ctx(), prim == GXV3D_STRIP ? SCE_GXM_PRIMITIVE_TRIANGLE_STRIP : SCE_GXM_PRIMITIVE_TRIANGLES,
		SCE_GXM_INDEX_FORMAT_U16, idx ? idx : gxvi_seq_idx(), count);
	if (r < 0) { gxvi_error(r); gxvi_drop(r); return r; }
	unsigned e = gxv_epoch();
	D.mesh[mesh].last_epoch = e;
	if (idx_mesh) D.mesh[idx_mesh].last_epoch = e;
	gxvi_count(1, count, 1, (unsigned)(now_us() - t0));
	return 0;
}

int gxv3d_draw(int mesh, unsigned byte_off, unsigned first_vertex, unsigned count, int prim, const Gxv3dDraw *d)
{
	return draw(mesh, byte_off, first_vertex, count, prim, d, NULL, 0, 0);
}

int gxv3d_draw_indexed(int mesh, unsigned byte_off, int idx_mesh, unsigned idx_byte_off, unsigned n, int prim,
	const Gxv3dDraw *d)
{
	uint8_t *ib = mesh_base(idx_mesh);
	if (!ib) { gxvi_drop(-1); return -1; }
	return draw(mesh, byte_off, 0, n, prim, d, (const uint16_t *)(ib + idx_byte_off), idx_mesh, 0);
}

static const void *mesh_base_ring(unsigned off)
{
	return (D.mesh[RING].live && off < D.mesh[RING].size) ? (const uint8_t *)D.mesh[RING].base + off : NULL;
}

int gxv3d_draw_list(const Gxv3dItem *it, unsigned n)
{
	if (!it) return -1;
	int ok = 0;
	D.lc.valid = 0;   /* light sets may have been rewritten by the caller since the last list */
	for (unsigned i = 0; i < n; i++) {
		const Gxv3dItem *t = &it[i];
		int r;
		if (t->idx_mesh) {
			uint8_t *ib = mesh_base(t->idx_mesh);
			if (!ib) { gxvi_drop(-1); continue; }
			r = draw(t->mesh, t->byte_off, t->first_vertex, t->count, t->prim, t->d, (const uint16_t *)(ib + t->idx_byte_off),
				t->idx_mesh, 1);
		} else r = draw(t->mesh, t->byte_off, t->first_vertex, t->count, t->prim, t->d, NULL, 0, 1);
		if (r >= 0) ok++;
	}
	return ok;
}
