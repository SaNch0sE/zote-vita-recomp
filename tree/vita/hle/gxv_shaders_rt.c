/* gxv_shaders_rt.c (release builds): our Cg sources (gxv_shader_src.c) compiled on the player's Vita with the player's
 * libshacccg.suprx, cached on the memory card. Own code; the module-loading approach is the public
 * one (load ur0:/data/libshacccg.suprx with sceKernelLoadStartModule, SceShaccCg API of the public vitasdk headers) - no
 * third-party code copied. See gxv_shaders.h. */
#include "gxv_shaders.h"
#include <psp2/shacccg.h>
#include <psp2/gxm.h>
#include <psp2/display.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <malloc.h>

typedef struct GxvShaderSrc { const char *name; int vp; const char *text; unsigned len; } GxvShaderSrc;
extern const GxvShaderSrc GXV_SHADER_SRC[];   /* gxv_shader_src.c (generated), order = GxvShaderSet fields */
extern const unsigned GXV_SHADER_SRC_N;

/* overridable for tests (gxv_shaders_rt_test_paths) */
static const char *g_mod_paths[2] = {"ur0:/data/libshacccg.suprx", "ur0:/data/external/libshacccg.suprx"};
static int g_from_cache;
static unsigned g_ms;
void gxv_shaders_rt_test_paths(const char *p0, const char *p1) { g_mod_paths[0] = p0; g_mod_paths[1] = p1; }

void gxv_sha256(const void *data, unsigned len, uint8_t out[32]);   /* gxv_sha256.c */

/* ---------------------------------------------------------------- cache files */
static void mkdirs(const char *dir)
{
	char p[160];
	snprintf(p, sizeof p, "%s", dir);
	for (char *c = p; *c; c++)
		if (*c == '/' && c > p && c[-1] != ':') { *c = 0; sceIoMkdir(p, 0777); *c = '/'; }
	sceIoMkdir(p, 0777);
}
static void cache_path(char *out, unsigned n, const char *dir, const GxvShaderSrc *s)
{
	uint8_t h[32];
	gxv_sha256(s->text, s->len, h);
	snprintf(out, n, "%s/%s-%02x%02x%02x%02x%02x%02x%02x%02x.gxp", dir, s->name, h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
}
static void *read_gxp(const char *path)
{
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0) return NULL;
	SceIoStat st;
	void *buf = NULL;
	if (sceIoGetstatByFd(fd, &st) >= 0 && st.st_size >= 16 && st.st_size < (1 << 20)) {
		unsigned size = (unsigned)st.st_size;
		buf = memalign(16, size);
		if (buf && (unsigned)sceIoRead(fd, buf, size) != size) { free(buf); buf = NULL; }
		if (buf && sceGxmProgramCheck((const SceGxmProgram *)buf) != 0) { free(buf); buf = NULL; }
	}
	sceIoClose(fd);
	return buf;
}
static int write_gxp(const char *path, const void *data, unsigned size)
{
	char tmp[176];
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	sceIoRemove(tmp);
	SceUID fd = sceIoOpen(tmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (fd < 0) return -1;
	int w = sceIoWrite(fd, data, size);
	sceIoClose(fd);
	if (w != (int)size) { sceIoRemove(tmp); return -1; }
	sceIoRemove(path);
	return sceIoRename(tmp, path) < 0 ? -1 : 0;
}

/* ---------------------------------------------------------------- compiler */
static const GxvShaderSrc *g_cur;
static SceShaccCgSourceFile g_src;
static SceShaccCgSourceFile *open_cb(const char *fn, const SceShaccCgSourceLocation *from, const SceShaccCgCompileOptions *o, const char **err)
{
	(void)o;
	if (from || !g_cur || strcmp(fn, g_cur->name) != 0) { *err = "include refused"; return NULL; }
	g_src.fileName = g_cur->name; g_src.text = g_cur->text; g_src.size = g_cur->len;
	return &g_src;
}
static void release_cb(const SceShaccCgSourceFile *f, const SceShaccCgCompileOptions *o) { (void)f; (void)o; }
static void *alloc_cb(unsigned int n) { return malloc(n); }

static int g_mod_loaded;
static int load_compiler(void)
{
	if (g_mod_loaded) { sceShaccCgSetDefaultAllocator(alloc_cb, free); return 0; }
	for (int i = 0; i < 2; i++) {
		SceIoStat st;
		if (!g_mod_paths[i] || sceIoGetstat(g_mod_paths[i], &st) < 0) continue;
		int status = 0;
		SceUID m = sceKernelLoadStartModule(g_mod_paths[i], 0, NULL, 0, NULL, &status);
		if (m >= 0) { g_mod_loaded = 1; sceShaccCgSetDefaultAllocator(alloc_cb, free); return 0; }
	}
	return -1;
}

static void *compile(const GxvShaderSrc *s, unsigned *size, char *err, unsigned errlen)
{
	g_cur = s;
	SceShaccCgCallbackList cb;
	sceShaccCgInitializeCallbackList(&cb, SCE_SHACCCG_TRIVIAL);
	cb.openFile = open_cb;
	cb.releaseFile = release_cb;
	SceShaccCgCompileOptions o;
	memset(&o, 0, sizeof o);
	sceShaccCgInitializeCompileOptions(&o);
	o.mainSourceFile = s->name;
	o.targetProfile = s->vp ? SCE_SHACCCG_PROFILE_VP : SCE_SHACCCG_PROFILE_FP;
	o.entryFunctionName = "main";
	o.locale = SCE_SHACCCG_ENGLISH;
	o.useFastmath = 0; o.useFastprecision = 0; o.useFastint = 0;   /* precision shortcuts off */
	const SceShaccCgCompileOutput *out = sceShaccCgCompileProgram(&o, &cb, 0);
	void *prog = NULL;
	if (out && out->programData && out->programSize && sceGxmProgramCheck((const SceGxmProgram *)out->programData) == 0) {
		prog = memalign(16, out->programSize);
		if (prog) { memcpy(prog, out->programData, out->programSize); *size = out->programSize; }
	} else if (err && errlen) {
		const char *m = out && out->diagnosticCount && out->diagnostics[0].message ? out->diagnostics[0].message : "no output";
		snprintf(err, errlen, "shader %s did not compile: %s", s->name, m);
	}
	if (out) sceShaccCgDestroyCompileOutput(out);
	return prog;
}

int gxv_shaders_get(GxvShaderSet *o, const char *dir, char *err, unsigned errlen)
{
	if (err && errlen) err[0] = 0;
	if (!o || !dir) return GXV_SH_MEM;
	SceUInt64 t0 = sceKernelGetProcessTimeWide();
	const void *p[8];
	unsigned n = GXV_SHADER_SRC_N < 8 ? GXV_SHADER_SRC_N : 8;
	int cached = 1, compiled = 0, rc = GXV_SH_OK;
	mkdirs(dir);
	for (unsigned i = 0; i < n && rc == GXV_SH_OK; i++) {
		char path[160];
		cache_path(path, sizeof path, dir, &GXV_SHADER_SRC[i]);
		p[i] = read_gxp(path);
		if (p[i]) continue;
		cached = 0;
		if (load_compiler() < 0) {
			if (err && errlen) snprintf(err, errlen, "libshacccg.suprx not found (ur0:data/libshacccg.suprx)");
			rc = GXV_SH_NO_COMPILER;
			break;
		}
		unsigned size = 0;
		compiled = 1;
		void *g = compile(&GXV_SHADER_SRC[i], &size, err, errlen);
		if (!g) { rc = GXV_SH_COMPILE; break; }
		if (write_gxp(path, g, size) < 0) {   /* works without the cache, only slower next time */
			if (err && errlen && !err[0]) snprintf(err, errlen, "cache not writable: %s", dir);
		}
		p[i] = g;
	}
	if (compiled) sceShaccCgReleaseCompiler();   /* only after a compile in THIS call: a second release crashes */
	if (rc != GXV_SH_OK) return rc;
	o->vp = p[0]; o->fp = p[1]; o->fo = p[2]; o->v3d_unlit = p[3]; o->v3d_lit = p[4]; o->v3d_skin = p[5]; o->v3d_skin4 = p[6]; o->v3d_dn = p[7];
	g_from_cache = cached;
	g_ms = (unsigned)((sceKernelGetProcessTimeWide() - t0) / 1000u);
	return GXV_SH_OK;
}

static int g_one_compiled;
const void *gxv_shader_one(const char *name, int vp, const char *text, unsigned len, const char *dir, char *err, unsigned errlen)
{
	GxvShaderSrc s = {name, vp, text, len};
	char path[160];
	unsigned size = 0;
	mkdirs(dir);
	cache_path(path, sizeof path, dir, &s);
	void *g = read_gxp(path);
	if (g) return g;
	if (load_compiler() < 0) { if (err && errlen) snprintf(err, errlen, "libshacccg.suprx not found (ur0:data/libshacccg.suprx)"); return NULL; }
	g_one_compiled = 1;
	g = compile(&s, &size, err, errlen);
	if (g) write_gxp(path, g, size);
	return g;
}
void gxv_shader_done(void) { if (g_one_compiled) sceShaccCgReleaseCompiler(); g_one_compiled = 0; }

int gxv_shaders_from_cache(unsigned *ms) { if (ms) *ms = g_ms; return g_from_cache; }

/* ---------------------------------------------------------------- error screen (no GXM): 5x7 glyphs scaled 3x */
static const struct { char c; uint8_t r[7]; } FONT[] = {
	{'A', {14, 17, 17, 31, 17, 17, 17}}, {'B', {30, 17, 17, 30, 17, 17, 30}}, {'C', {14, 17, 16, 16, 16, 17, 14}},
	{'D', {30, 17, 17, 17, 17, 17, 30}}, {'E', {31, 16, 16, 30, 16, 16, 31}}, {'F', {31, 16, 16, 30, 16, 16, 16}},
	{'G', {14, 17, 16, 23, 17, 17, 15}}, {'H', {17, 17, 17, 31, 17, 17, 17}}, {'I', {14, 4, 4, 4, 4, 4, 14}},
	{'J', {7, 2, 2, 2, 2, 18, 12}}, {'K', {17, 18, 20, 24, 20, 18, 17}}, {'L', {16, 16, 16, 16, 16, 16, 31}},
	{'M', {17, 27, 21, 21, 17, 17, 17}}, {'N', {17, 17, 25, 21, 19, 17, 17}}, {'O', {14, 17, 17, 17, 17, 17, 14}},
	{'P', {30, 17, 17, 30, 16, 16, 16}}, {'Q', {14, 17, 17, 17, 21, 18, 13}}, {'R', {30, 17, 17, 30, 20, 18, 17}},
	{'S', {15, 16, 16, 14, 1, 1, 30}}, {'T', {31, 4, 4, 4, 4, 4, 4}}, {'U', {17, 17, 17, 17, 17, 17, 14}},
	{'V', {17, 17, 17, 17, 17, 10, 4}}, {'W', {17, 17, 17, 21, 21, 21, 10}}, {'X', {17, 17, 10, 4, 10, 17, 17}},
	{'Y', {17, 17, 10, 4, 4, 4, 4}}, {'Z', {31, 1, 2, 4, 8, 16, 31}}, {'0', {14, 17, 19, 21, 25, 17, 14}},
	{'1', {4, 12, 4, 4, 4, 4, 14}}, {'2', {14, 17, 1, 2, 4, 8, 31}}, {'3', {31, 2, 4, 2, 1, 17, 14}},
	{'4', {2, 6, 10, 18, 31, 2, 2}}, {'5', {31, 16, 30, 1, 1, 17, 14}}, {'6', {6, 8, 16, 30, 17, 17, 14}},
	{'7', {31, 1, 2, 4, 8, 8, 8}}, {'8', {14, 17, 17, 14, 17, 17, 14}}, {'9', {14, 17, 17, 15, 1, 2, 12}},
	{'.', {0, 0, 0, 0, 0, 12, 12}}, {':', {0, 12, 12, 0, 12, 12, 0}}, {'/', {1, 1, 2, 4, 8, 16, 16}},
	{'-', {0, 0, 0, 31, 0, 0, 0}}, {'_', {0, 0, 0, 0, 0, 0, 31}}, {'(', {2, 4, 8, 8, 8, 4, 2}},
	{')', {8, 4, 2, 2, 2, 4, 8}}, {',', {0, 0, 0, 0, 12, 4, 8}}, {'!', {4, 4, 4, 4, 4, 0, 4}}, {'\'', {4, 4, 8, 0, 0, 0, 0}}};

static void put_text(uint32_t *fb, int x, int y, const char *t, uint32_t col)
{
	for (; *t; t++, x += 18) {
		char c = *t >= 'a' && *t <= 'z' ? (char)(*t - 32) : *t;
		const uint8_t *g = NULL;
		for (unsigned i = 0; i < sizeof FONT / sizeof FONT[0]; i++) if (FONT[i].c == c) { g = FONT[i].r; break; }
		if (!g || x > 960 - 18) continue;
		for (int r = 0; r < 7; r++)
			for (int b = 0; b < 5; b++)
				if (g[r] >> (4 - b) & 1)
					for (int dy = 0; dy < 3; dy++)
						for (int dx = 0; dx < 3; dx++) fb[(y + r * 3 + dy) * 960 + x + b * 3 + dx] = col;
	}
}

void gxv_text_screen(const char *title, const char *const *lines, unsigned n, unsigned timeout_ms)
{
	SceUID u = sceKernelAllocMemBlock("gxv_err", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 2u << 20, NULL);
	void *base = NULL;
	if (u < 0 || sceKernelGetMemBlockBase(u, &base) < 0) return;
	uint32_t *fb = base;
	for (unsigned i = 0; i < 960 * 544; i++) fb[i] = 0xff301010u;
	put_text(fb, 40, 60, title, 0xff40c0ffu);
	for (unsigned i = 0; i < n && i < 10; i++) put_text(fb, 40, 130 + 30 * (int)i, lines[i], i ? 0xffc0c0c0u : 0xffffffffu);
	put_text(fb, 40, 460, "PRESS ANY BUTTON TO EXIT", 0xff80ff80u);
	SceDisplayFrameBuf d;
	memset(&d, 0, sizeof d);
	d.size = sizeof d; d.base = fb; d.pitch = 960; d.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8; d.width = 960; d.height = 544;
	sceDisplaySetFrameBuf(&d, SCE_DISPLAY_SETBUF_NEXTFRAME);
	SceUInt64 t0 = sceKernelGetProcessTimeWide();
	for (;;) {
		SceCtrlData pad;
		memset(&pad, 0, sizeof pad);
		sceCtrlPeekBufferPositive(0, &pad, 1);
		if (pad.buttons) break;
		if (timeout_ms && sceKernelGetProcessTimeWide() - t0 > (SceUInt64)timeout_ms * 1000u) break;
		sceKernelDelayThread(50000);
	}
	sceKernelFreeMemBlock(u);
}
void gxv_shaders_fatal_screen(const char *msg, unsigned timeout_ms)
{
	const char *const lines[] = {msg ? msg : "", "", "THE SHADERS ARE COMPILED ON YOUR VITA AT THE",
		"FIRST START WITH LIBSHACCCG.SUPRX. INSTALL IT", "TO UR0:DATA/LIBSHACCCG.SUPRX (SEE README)."};
	gxv_text_screen("PS2RC-VITA CANNOT START", lines, 5, timeout_ms);
}
