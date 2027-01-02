/* zd_gxm.c - zoe_draw.c's draws on the Vita's GPU.
 *
 * Its own thread on core 1 reads the game's display lists (zd_kick) and draws; the game's thread only queues where a list
 * starts. Context, frames and texture memory are gxv's; the programs are made here, a variant per need, compiled on the
 * console at first use and cached.
 *
 * Numbers: a GS colour or alpha of 128 is "1.0" when it multiplies. Alpha here is always twice the GS's (128 -> 1.0),
 * in palettes, blending and the frame buffer; colours stay 0..255 -> 0..1 and the texture program multiplies by 255/128.
 * Depth: 1 - z / 2^24, so smaller is nearer, unlike the GS's. */
#include <stddef.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arm_neon.h>
#include <psp2/gxm.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include "hle.h"
#include "gxv.h"
#include "gxv_int.h"
#include "gxv_shaders.h"
#include <arm_neon.h>
#include "zoe_movie.h"
#include "zoe_load.h"
#include "zoe_start.h"
#include "zoe_draw.h"
#include "zoe.h"

#define SHADERS VITA_ROOT "shaders"
#define GW 512.f                                         /* the game's picture */
#define GH 255.6f                                        /* 256 lines; the game's full-height shapes end a quarter line early */

typedef struct { const char *name; int vp; const char *text; unsigned len; } GxvShaderSrc;
extern const GxvShaderSrc GXV_SHADER_SRC[];              /* gxv_shader_src.c */

static uint8_t gs_memory[0x400000] __attribute__((aligned(16)));
uint8_t *zd_gsm = gs_memory;

static struct { unsigned frames, merged, tex_new, pal_new, no_memory, no_program, skipped, unseen, away, empty, cut, late, outside, behind; unsigned us_wait, us_busy, us_tex, us_tail; } S;
int vita_spare_core(void);                               /* hle_vita_bare.c */
static int alive, with_sampler;                          /* with_sampler: --draw 2 */
static uint32_t pass_now;                                /* the game's, when it sent the list being read */

/* ------------------------------------------------------------------ programs */
static const char VS[] =
"#if PLACED\n"                                           /* placed() has done the rest: w is where the texture's q was */
"void main(float3 aPos, float3 aUV, float4 aCol,\n"
"  out float4 oPos : POSITION, out half4 oCol : TEXCOORD2, out float2 oUV : TEXCOORD0, out float oFog : TEXCOORD1)\n"
"{\n"
"  oPos = float4(aPos, aUV.z); oCol = aCol * (255.0 / 128.0); oUV = aUV.xy; oFog = 0.0;\n"
"}\n"
"#elif FLAT\n"
"void main(float3 aPos, float3 aUV, float4 aCol, uniform float4 uM[4], uniform float4 uScale, uniform float4 uOffset, uniform float4 uDepth, uniform float4 uTile,\n"
"  out float4 oPos : POSITION, out half4 oCol : TEXCOORD2, out float2 oUV : TEXCOORD0, out float oFog : TEXCOORD1)\n"
"{\n"
"  float4 c = uM[0] * aPos.x + uM[1] * aPos.y + uM[2] * aPos.z + uM[3];\n"
"  float h = c.w + uDepth.x;\n"
"  c.z = uDepth.z > 0.0 ? (c.z + uDepth.y) / h * c.w : c.z - uDepth.y / h;\n"
"  oPos = float4(c.xyz * uScale.xyz + uOffset.xyz * c.w, c.w);\n"
"  oCol = aCol * (255.0 / 128.0); oUV = aUV.xy / aUV.z * uTile.xy; oFog = uDepth.w;\n"
"}\n"
"#else\n"
"void main(float4 aPos, float4 aNrm, float2 aUV, float4 aCol, uniform float4 uM[4],\n"
"#if BONES > 0\n"
"  uniform float4 uB[4],\n"
"#endif\n"
"#if BONES > 1\n"
"  uniform float4 uB2[4],\n"
"#endif\n"
"#if COLOUR == 0\n"
"  uniform float4 uL[3], uniform float4 uLC[4],\n"
"#endif\n"
"#if COLOUR == 2 && UV < 3\n"
"  uniform float4 uPoint, uniform float4 uPointC,\n"
"#endif\n"
"#if UV > 0\n"
"  uniform float4 uE[4],\n"
"#endif\n"
"  uniform float4 uAmb, uniform float4 uFogV, uniform float4 uMisc, uniform float4 uTile,\n"
"  out float4 oPos : POSITION, out half4 oCol : TEXCOORD2, out float2 oUV : TEXCOORD0, out float oFog : TEXCOORD1)\n"
"{\n"
"  float3 p = aPos.xyz * uMisc.x, n = aNrm.xyz * (1.0 / 4096.0), rp = p, rn = n;\n"
"#if BONES > 0\n"
"  float w0 = aPos.w * (1.0 / 4096.0);\n"
"#if BONES > 1\n"
"  float w1 = aNrm.w * (1.0 / 4096.0), w2 = 1.0 - w0 - w1;\n"
"#else\n"
"  float w1 = 1.0 - w0;\n"
"#endif\n"
"  p = rp * w0 + (uB[0].xyz * rp.x + uB[1].xyz * rp.y + uB[2].xyz * rp.z + uB[3].xyz) * w1;\n"
"  n = rn * w0 + (uB[0].xyz * rn.x + uB[1].xyz * rn.y + uB[2].xyz * rn.z) * w1;\n"
"#if BONES > 1\n"
"  p += (uB2[0].xyz * rp.x + uB2[1].xyz * rp.y + uB2[2].xyz * rp.z + uB2[3].xyz) * w2;\n"
"  n += (uB2[0].xyz * rn.x + uB2[1].xyz * rn.y + uB2[2].xyz * rn.z) * w2;\n"
"#endif\n"
"#endif\n"
"  oPos = uM[0] * p.x + uM[1] * p.y + uM[2] * p.z + uM[3];\n"
"#if COLOUR == 0\n"
"  float4 l = max(uL[0] * n.x + uL[1] * n.y + uL[2] * n.z, 0.0);\n"
"  float4 c = uAmb + uLC[0] * l.x + uLC[1] * l.y + uLC[2] * l.z + uLC[3] * l.w;\n"
"#elif COLOUR == 3 || UV == 3\n"
"  float4 c = uAmb;\n"
"#else\n"
"  float4 c = float4(uAmb.rgb + aCol.rgb, uAmb.a);\n"
"#if COLOUR == 2\n"
"  float3 to = uPoint.xyz - p; float d = dot(to, n);\n"
"  if (d > 0.0) c.rgb += uPointC.rgb * saturate(d * uPoint.w - d * uPointC.w / length(to));\n"
"#endif\n"
"#endif\n"
"  c.rgb = min(c.rgb, uMisc.y);\n"
"  if (uMisc.z >= 0.0) c.a = uMisc.z;\n"
"  oCol = saturate(c) * (255.0 / 128.0);\n"
"  oFog = clamp(oPos.w * uFogV.x + uFogV.y, uFogV.z, uFogV.w);\n"
"#if UV == 0\n"
"  oUV = aUV * (1.0 / 4096.0) * uTile.xy;\n"
"#else\n"
"#if UV == 1\n"
"  float3 e = rp - float3(uE[0].z, uE[1].z, uE[2].z);\n"
"#else\n"
"  float3 e = rn;\n"
"#endif\n"
"#if UV == 3\n"                                          /* the picture at this very place, moved by the normal */
"  e.z = 1.0;\n"
"  oUV = uE[3].xy + uE[3].zw * oPos.xy / oPos.w + uE[0].xy * e.x + uE[1].xy * e.y + uE[2].xy * e.z;\n"
"#else\n"
"  oUV = uE[3].xy + uE[0].xy * e.x + uE[1].xy * e.y + uE[2].xy * e.z;\n"
"  oUV *= uTile.xy;\n"
"#endif\n"
"#endif\n"
"}\n"
"#endif\n";

static const char FS[] =
/* The colour comes doubled from the vertex program (the GS's 128 is 1.0), in half precision: most of the GPU's time is this program on
 * layers of smoke and light over each other. What leaves it is cut to 0..1 anyway; before the fog it has to be done here. */
"half4 main(float2 uv : TEXCOORD0, half4 c : TEXCOORD2, half f : TEXCOORD1, uniform sampler2D tex, uniform half4 uFog, uniform half4 uTest) : COLOR\n"
"{\n"
"  half4 o = c;\n"
"#if TEX\n"
"#if TEXALPHA\n"
"  half4 t = tex2D(tex, uv);\n"
"#if FAINT && TEST == 0\n"
"  o = t * c - half4(0.0, 0.0, 0.0, 1.0 / 128.0);\n"    /* the GS cuts alpha to steps of 1/128 and then what it adds to the picture to whole numbers: about a step less in all, and layers of smoke add that up. To cut it here, too, takes the GPU a third longer */
"#else\n"
"  o = t * c;\n"
"#endif\n"
"#else\n"
"  half3 t = tex2D(tex, uv).rgb; o.rgb = t * c.rgb;\n"
"#endif\n"
"#else\n"
"  o.rgb *= 128.0 / 255.0;\n"                          /* without a texture the colour is taken as it is */
"#endif\n"
"#if TEST == 1\n"
"  if (o.a < uTest.x) discard;\n"
"#elif TEST == 2\n"
"  if (o.a > uTest.y) discard;\n"
"#elif TEST == 3\n"
"  if (o.a < uTest.x || o.a > uTest.y) discard;\n"
"#endif\n"
"#if FAINT && TEST > 0\n"
"  o.a -= 1.0 / 128.0;\n"
"#endif\n"
"#if FOG\n"
"  o.rgb = lerp(uFog.rgb, min(o.rgb, half3(1.0)), f);\n"
"#endif\n"
"#if FIXED\n"
"  o.a = uTest.z;\n"
"#endif\n"
"  return o;\n"
"}\n";

static const void *program(const char *kind, const char *defs, int vp, const char *body)
{
    static char text[8192];
    char name[32], err[200] = "";
    int n = snprintf(text, sizeof text, "%s%s", defs, body);
    snprintf(name, sizeof name, "zoe_%s", kind);
    const void *g = gxv_shader_one(name, vp, text, (unsigned)n, SHADERS, err, sizeof err);
    if (!g) LOG("zd_gxm: %s: %s\n--- options:\n%s", name, err, defs);
    return g;
}

enum { U_M, U_SCALE, U_OFFSET, U_DEPTH, U_B, U_B2, U_L, U_LC, U_POINT, U_POINTC, U_E, U_AMB, U_FOGV, U_MISC, U_TILE, U_N };
static const char *const U_NAME[U_N] = {"uM", "uScale", "uOffset", "uDepth", "uB", "uB2", "uL", "uLC", "uPoint", "uPointC", "uE", "uAmb", "uFogV", "uMisc", "uTile"};
typedef struct { int tried; const SceGxmProgram *gxp; SceGxmShaderPatcherId id; SceGxmVertexProgram *vp; const SceGxmProgramParameter *u[U_N]; int16_t to[U_N]; uint32_t size; } Vs;
static Vs vss[64];                                       /* bones | colour << 2 | uv << 4; 63: flat */
#define VS_FLAT 63
#define VS_PLACED 62                                     /* flat, in clip space already */

/* Where a constant lies in the buffer, in words, found by letting the library write one; -1: not in one piece, the library does it. */
static int constant_at(const SceGxmProgramParameter *p)
{
    static float b[256], f[16];
    unsigned n = sceGxmProgramParameterGetArraySize(p) * sceGxmProgramParameterGetComponentCount(p), at = 0;
    if (!n || n > 16) return -1;
    memset(b, 0, sizeof b);
    for (unsigned i = 0; i < 16; i++) f[i] = (float)(i + 1);
    if (sceGxmProgramParameterGetResourceIndex(p) + n > 256 || sceGxmSetUniformDataF(b, p, 0, n, f) < 0) return -1;
    while (at < 256 && b[at] == 0) at++;
    return at + n <= 256 && !memcmp(b + at, f, 4 * n) ? (int)at : -1;
}
static Vs *vertex_program(unsigned key)
{
    Vs *v = &vss[key];
    if (v->tried) return v->vp ? v : NULL;
    v->tried = 1;
    char defs[128];
    int flat = key == VS_FLAT || key == VS_PLACED;
    snprintf(defs, sizeof defs, "#define PLACED %d\n#define FLAT %d\n#define BONES %u\n#define COLOUR %u\n#define UV %u\n", key == VS_PLACED, flat, flat ? 0 : key & 3, flat ? 0 : key >> 2 & 3, flat ? 0 : key >> 4 & 3);
    v->gxp = program("v", defs, 1, VS);
    if (!v->gxp || sceGxmShaderPatcherRegisterProgram(gxvi_patcher(), v->gxp, &v->id) < 0) return NULL;
    for (int i = 0; i < U_N; i++) { v->u[i] = sceGxmProgramFindParameterByName(v->gxp, U_NAME[i]); v->to[i] = (int16_t)(v->u[i] ? constant_at(v->u[i]) : -1); if (v->u[i] && v->to[i] < 0) LOG("zd_gxm: %s of vertex program %u goes through the library\n", U_NAME[i], key); }
    v->size = (sceGxmProgramGetDefaultUniformBufferSize(v->gxp) + 15) & ~15u;
    static const struct { const char *n; uint8_t off, fmt, count; } I[4] = {{"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_S16, 4}, {"aNrm", 8, SCE_GXM_ATTRIBUTE_FORMAT_S16, 4},
        {"aUV", 16, SCE_GXM_ATTRIBUTE_FORMAT_S16, 2}, {"aCol", 20, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4}},
        F[3] = {{"aPos", 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3}, {"aUV", 12, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3}, {"aCol", 24, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4}};
    SceGxmVertexAttribute a[4];
    int n = 0;
    memset(a, 0, sizeof a);
    for (int i = 0; i < (flat ? 3 : 4); i++) {
        const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(v->gxp, flat ? F[i].n : I[i].n);
        if (!p) continue;                                /* unused in this variant */
        a[n].offset = flat ? F[i].off : I[i].off; a[n].format = flat ? F[i].fmt : I[i].fmt;
        a[n].componentCount = flat ? F[i].count : I[i].count; a[n++].regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(p);
    }
    SceGxmVertexStream st = {flat ? sizeof(ZdVertF) : sizeof(ZdVertI), SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
    int r = sceGxmShaderPatcherCreateVertexProgram(gxvi_patcher(), v->id, a, (unsigned)n, &st, 1, &v->vp);
    if (r < 0) { LOG("zd_gxm: vertex program %u: %08x\n", key, (unsigned)r); v->vp = NULL; return NULL; }
    return v;
}

/* fragment programs: TEX 1, TEXALPHA 2, TEST 4 8, FOG 16, FIXED 32, FAINT 64 */
static struct { int tried; const SceGxmProgram *gxp; SceGxmShaderPatcherId id; const SceGxmProgramParameter *fog, *test; unsigned unit; } fss[128];
static struct { uint32_t key; SceGxmFragmentProgram *fp; } fps[512];
static unsigned nfp;
enum { B_NONE, B_LERP, B_ADD, B_ADD_DEST, B_SUB, B_SCALE, B_MASKED, B_LERP_SMALL, B_ADD_SMALL };
static SceGxmFragmentProgram *fragment_program(unsigned fk, unsigned blend, unsigned mask, unsigned vkey)
{
    uint32_t key = fk | blend << 7 | mask << 11 | vkey << 13 | 1u << 31;
    static uint16_t quick[256];                          /* where a key was found the last time */
    uint16_t *hint = &quick[key * 0x9E3779B1u >> 24];
    if (*hint < nfp && fps[*hint].key == key) return fps[*hint].fp;
    for (unsigned i = 0; i < nfp; i++) if (fps[i].key == key) { *hint = (uint16_t)i; return fps[i].fp; }
    if (nfp == 512) return NULL;
    if (!fss[fk].tried) {
        fss[fk].tried = 1;
        char defs[160];
        snprintf(defs, sizeof defs, "#define TEX %u\n#define TEXALPHA %u\n#define TEST %u\n#define FOG %u\n#define FIXED %u\n#define FAINT %u\n", fk & 1, fk >> 1 & 1, fk >> 2 & 3, fk >> 4 & 1, fk >> 5 & 1, fk >> 6 & 1);
        fss[fk].gxp = program("f", defs, 0, FS);
        if (fss[fk].gxp && sceGxmShaderPatcherRegisterProgram(gxvi_patcher(), fss[fk].gxp, &fss[fk].id) < 0) fss[fk].gxp = NULL;
        if (fss[fk].gxp) {
            fss[fk].fog = sceGxmProgramFindParameterByName(fss[fk].gxp, "uFog");
            fss[fk].test = sceGxmProgramFindParameterByName(fss[fk].gxp, "uTest");
            const SceGxmProgramParameter *tex = sceGxmProgramFindParameterByName(fss[fk].gxp, "tex");
            fss[fk].unit = tex ? sceGxmProgramParameterGetResourceIndex(tex) : 0;
        }
    }
    SceGxmFragmentProgram *fp = NULL;
    if (fss[fk].gxp) {
        static const uint8_t F[9][3] = {
            {SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_BLEND_FUNC_ADD}, {SCE_GXM_BLEND_FACTOR_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, SCE_GXM_BLEND_FUNC_ADD},
            {SCE_GXM_BLEND_FACTOR_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FUNC_ADD}, {SCE_GXM_BLEND_FACTOR_DST_ALPHA, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FUNC_ADD},
            {SCE_GXM_BLEND_FACTOR_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT}, {SCE_GXM_BLEND_FACTOR_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_BLEND_FUNC_ADD},
            {SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FUNC_ADD},
            {SCE_GXM_BLEND_FACTOR_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, SCE_GXM_BLEND_FUNC_ADD}, {SCE_GXM_BLEND_FACTOR_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FUNC_ADD}};
        SceGxmBlendInfo bi;
        memset(&bi, 0, sizeof bi);
        bi.colorMask = mask == 0 ? SCE_GXM_COLOR_MASK_NONE : mask == 1 ? SCE_GXM_COLOR_MASK_R | SCE_GXM_COLOR_MASK_G | SCE_GXM_COLOR_MASK_B : mask == 2 ? SCE_GXM_COLOR_MASK_A : SCE_GXM_COLOR_MASK_ALL;
        bi.colorSrc = F[blend][0]; bi.colorDst = F[blend][1]; bi.colorFunc = F[blend][2];
        bi.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE; bi.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO; bi.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
        if (blend == B_LERP_SMALL) bi.alphaDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;      /* the small picture's alpha: how much of what is behind is covered */
        if (blend == B_ADD_SMALL) { bi.alphaSrc = SCE_GXM_BLEND_FACTOR_ZERO; bi.alphaDst = SCE_GXM_BLEND_FACTOR_ONE; }
        int r = sceGxmShaderPatcherCreateFragmentProgram(gxvi_patcher(), fss[fk].id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE,
            blend == B_NONE && mask == 3 ? NULL : &bi, vss[vkey].gxp, &fp);
        if (r < 0) { LOG("zd_gxm: fragment program %x: %08x\n", key, (unsigned)r); fp = NULL; }
    }
    fps[nfp].key = key; fps[nfp++].fp = fp;
    return fp;
}

/* ------------------------------------------------------------------ textures */
#define TEX_LIMIT (48u << 20)                            /* above it only the last frames' textures stay */
#define NTEX 4096                                        /* a power of two */
typedef struct { uint64_t key; uint32_t ver; int h; unsigned used; } Tx;     /* texels; key 0: free; h < 0: cannot */
static Tx txs[NTEX];
static uint32_t ntx;

/* The game fades by changing palettes, so they are kept apart from the texels: slots of 256 colours, the oldest goes first. */
#define NPAL 2048
typedef struct { uint32_t key, ver; unsigned used; uint8_t amin, amax; } Pal;
static Pal pals[NPAL];
static uint32_t (*pal_mem)[256];
static Pal *palette(uint64_t tex0)
{
    static struct { uint32_t key, uploads; Pal *p; } seen[512];                                    /* a scene outside has more than 64 */
    uint32_t key = (uint32_t)(tex0 >> 37 & 0x3FFFF) | (uint32_t)(tex0 >> 20 & 63) << 20 | 1u << 31, m = key * 0x9E3779B1u >> 23;
    if (seen[m].key == key && seen[m].uploads == zd_uploads && seen[m].p->used == S.frames) return seen[m].p;    /* used in this frame: still there */
    uint32_t ver = zd_palette_version(tex0);
    uint32_t set = ((key ^ ver) * 0x9E3779B1u >> 16) % (NPAL / 8) * 8;
    Pal *o = NULL;
    for (Pal *p = pals + set; p < pals + set + 8; p++) {
        if (p->key == key && p->ver == ver) { p->used = S.frames; seen[m].key = key; seen[m].uploads = zd_uploads; seen[m].p = p; return p; }
        if (!o || p->used < o->used) o = p;
    }
    if (o->key && S.frames - o->used < 4) return NULL;   /* the GPU may still need all eight */
    uint32_t c[256], n = zd_palette(tex0, c);
    o->key = key; o->ver = ver; o->used = S.frames; o->amin = 255; o->amax = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t a = c[i] >> 24;
        if (a < o->amin) o->amin = (uint8_t)a;
        if (a > o->amax) o->amax = (uint8_t)a;
        c[i] = (c[i] & 0xFFFFFF) | (a >= 128 ? 255 : 2 * a) << 24;
    }
    memcpy(pal_mem[o - pals], c, 4 * n);
    S.pal_new++;
    return o;
}

static unsigned tex_bytes(void) { GxvStats g; gxv_stats(&g); return g.tex_bytes; }
static uint32_t slot_of(uint64_t key, uint32_t ver) { return (uint32_t)((key ^ (uint64_t)ver << 20) * 0x9E3779B97F4A7C15ull >> 52); }
static void tex_trim(void)                               /* forgets what was not drawn for a while; the table is made anew */
{
    static Tx keep[NTEX];
    uint32_t n = 0, old = ntx > NTEX / 2 || tex_bytes() > TEX_LIMIT ? 4 : 300;
    for (uint32_t i = 0; i < NTEX; i++) {
        if (!txs[i].key) continue;
        if (S.frames - txs[i].used > old) { if (txs[i].h > 0) gxv_tex_destroy(txs[i].h); }
        else keep[n++] = txs[i];
    }
    memset(txs, 0, sizeof txs);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t s = slot_of(keep[i].key, keep[i].ver);
        while (txs[s & (NTEX - 1)].key) s++;
        txs[s & (NTEX - 1)] = keep[i];
    }
    ntx = n;
}
static struct { uint32_t at; Tx t; } picture = {.at = ~0u};      /* a movie's: drawn from where the decoder put it */
static struct { uint32_t at, n[2]; int h[2]; unsigned came, asked, away, drawn, gone, told; float y[2]; ZdLost why; } halves = {.at = ~0u};      /* of this frame: the upper and the lower one, as bits */
void zd_be_picture(uint32_t at, uint32_t n, uint32_t line)
{
    static struct { void *p; int h; } known[32];
    void *p = at == ~0u ? NULL : zoe_movie_at(n);
    static uint32_t upper, torn;
    if (p && !line) upper = n;
    else if (p && n != upper && !torn++) LOG("zd_gxm: a movie's halves are of two pictures, %u and %u\n", (unsigned)upper, (unsigned)n);
    picture.at = ~0u;
    if (!p) { halves.gone++; halves.why = zd_lost; return; }
    halves.at = at; halves.came |= line ? 2 : 1; halves.n[line != 0] = n;
    p = (uint8_t *)p + line * 512 * 4;
    for (int i = 0; i < 32; i++) {
        if (!known[i].p) { known[i].h = gxv_tex_wrap(p, 512, 256); known[i].p = p; }
        if (known[i].p == p) { if (known[i].h > 0) { picture.at = at; picture.t.h = halves.h[line != 0] = known[i].h; } return; }
    }
}
/* What the game calls a sheet of 512x512 often reaches over other textures behind it. When one of those is loaded, at the start of an explosion
 * for instance, a few blocks of a thousand are new, and four such sheets took 20 ms to make again. So of large ones each block's number is
 * remembered, and only what is new is put into the texture there is, unless something in this frame was drawn with it as it was. */
enum { NBIG = 32, BIG_BLOCKS = 1024, BIG_NEW = 256 };
static unsigned patched;
static int patch(uint64_t key, uint32_t ver, uint64_t tex0, ZdRect r, uint32_t slot)      /* 1: the texture for (key, ver) is in that slot */
{
    static struct { uint64_t key; uint32_t ver; unsigned used; uint32_t known[BIG_BLOCKS]; } big[NBIG];
    static uint16_t xy[BIG_NEW][2];
    int four = (tex0 >> 20 & 63) == 0x14, i, old = 0;
    uint32_t blocks = r.w * r.h >> (four ? 9 : 8);
    if (((tex0 >> 20 & 63) != 0x13 && !four) || r.w * r.h < 1u << 16 || blocks > BIG_BLOCKS || (r.w | r.x) & 31 || (r.h | r.y) & 15) return 0;
    for (i = 0; i < NBIG && big[i].key != key; i++) if (big[i].used < big[old].used) old = i;
    if (i == NBIG) {
        i = old;
        memset(&big[i], 0, sizeof big[i]);
        big[i].key = key;
        zd_tex_changes(tex0, r, big[i].known, xy, 0);
        big[i].ver = ver; big[i].used = S.frames;
        return 0;
    }
    uint32_t s = slot_of(key, big[i].ver), n = zd_tex_changes(tex0, r, big[i].known, xy, BIG_NEW);
    Tx *t = NULL;
    for (; txs[s & (NTEX - 1)].key; s++) if (txs[s & (NTEX - 1)].key == key && txs[s & (NTEX - 1)].ver == big[i].ver) { t = &txs[s & (NTEX - 1)]; break; }
    big[i].ver = ver; big[i].used = S.frames;
    if (!t || t->h <= 0 || t->used == S.frames || n > BIG_NEW || n * 4 > blocks) return 0;
    for (uint32_t k = 0; k < n; k++) {
        uint8_t px[256];
        zd_tex_read(tex0, (ZdRect){r.x + xy[k][0], r.y + xy[k][1], four ? 32 : 16, 16, 0}, px, 16);
        if (gxv_tex_patch(t->h, four ? xy[k][0] / 2 : xy[k][0], xy[k][1], px, 16, 16, 16) < 0) return 0;
    }
    txs[slot] = (Tx){key, ver, t->h, S.frames};
    *t = (Tx){.key = 1};                                 /* nothing any more, but the search goes on behind it */
    ntx++; patched++;
    return 1;
}
static Tx *texture(uint64_t tex0, ZdRect r, int tiled)       /* tiled: r.h is all of it, not only the lines used */
{
    static struct { uint64_t key; uint32_t uploads, ver, state; ZdBlocks at; } seen[1024];      /* what a TEX0 meant when it was last looked at */
    if ((tex0 & 0x3FFF) == picture.at && !(tex0 >> 20 & 63) && r.w == 512) { halves.asked |= picture.t.h == halves.h[1] ? 2 : 1; return &picture.t; }
    /* 34 bits of TEX0, then the part of it: mixed, for the width of the key; the contents' number has the size too */
    uint64_t key = ((tex0 & 0x3FFFFFFFFull) | (uint64_t)(r.x ^ r.y << 10 ^ r.h * 0x2F0B4C47u ^ r.w * 0x9E3779B1u ^ r.part << 28) << 34) | 1ull << 63;
    uint32_t m = (uint32_t)(key * 0x9E3779B97F4A7C15ull >> 54), ver;
    if (seen[m].key == key && (seen[m].uploads == zd_uploads || seen[m].state == zd_state_of(seen[m].at))) ver = seen[m].ver;
    else { ver = zd_tex_version(tex0, r, &seen[m].at); seen[m].key = key; seen[m].ver = ver; seen[m].state = zd_state_of(seen[m].at); }
    seen[m].uploads = zd_uploads;
    uint32_t s = slot_of(key, ver);
    for (; txs[s & (NTEX - 1)].key; s++) {
        Tx *t = &txs[s & (NTEX - 1)];
        if (t->key == key && t->ver == ver) { t->used = S.frames; return t; }
    }
    if (ntx > NTEX * 3 / 4) return NULL;                 /* trimmed at the next frame */
    if (patch(key, ver, tex0, r, s & (NTEX - 1))) return &txs[s & (NTEX - 1)];
    int psm = tex0 >> 20 & 63, pal = psm == 0x13 || psm == 0x1B ? 256 : psm == 0x14 || psm == 0x24 || psm == 0x2C ? 16 : 0;
    uint32_t w = r.w, h = tiled ? r.h : 1u << (tex0 >> 30 & 15), stride = pal == 256 ? w : pal ? (w + 1) / 2 : 4 * w;
    if (w > 1024 || h > 1024) return NULL;
    static uint8_t px[1024 * 1024 * 4];
    SceUInt64 t0 = sceKernelGetProcessTimeWide();
    int g = gxv_tex_create_fmt(w, h, pal == 256 ? GXV_TEX_P8 : pal ? GXV_TEX_P4 : GXV_TEX_RGBA8);
    if (g <= 0) { S.no_memory++; return NULL; }          /* again in the next frame */
    SceUInt64 t1 = sceKernelGetProcessTimeWide();
    zd_tex_read(tex0, r, px, stride);
    SceUInt64 t2 = sceKernelGetProcessTimeWide();
    if (!pal) for (uint32_t i = 0; i < w * r.h; i++) px[4 * i + 3] = px[4 * i + 3] >= 128 ? 255 : (uint8_t)(2 * px[4 * i + 3]);
    gxv_tex_update(g, px, stride);
    Tx *t = &txs[s & (NTEX - 1)];
    t->key = key; t->ver = ver; t->used = S.frames; t->h = g;
    ntx++; S.tex_new++;
    SceUInt64 t3 = sceKernelGetProcessTimeWide();
    S.us_tex += (unsigned)(t3 - t0);
    if (with_sampler && t3 - t0 > 2000) LOG("DRAW   slow texture, pass %u: %ux%u format %02x at %04x (from %u,%u), ms: made %.1f, read %.1f, written %.1f\n", (unsigned)pass_now, (unsigned)w, (unsigned)h, (unsigned)psm, (unsigned)(tex0 & 0x3FFF),
        (unsigned)r.x, (unsigned)r.y, (float)(t1 - t0) / 1000.f, (float)(t2 - t1) / 1000.f, (float)(t3 - t2) / 1000.f);
    return t;
}

/* ------------------------------------------------------------------ the frame's vertices and indices */
#define ARENA (3u << 20)                                 /* per frame; three frames */
static uint8_t *arena;
static uint32_t at_v, at_i, end_v, end_i;
#define ARENA_I (1u << 20)
#define KEPT (16u << 20)                                 /* models, drawn from where they are */
static uint8_t *kept;
static uint32_t kept_n[ZD_SHELVES];
_Static_assert(KEPT == ZD_SHELVES * ZD_SHELF_BYTES, "the shelves");
static void carried_out(void);
void *zd_be_alloc(uint32_t k, uint32_t size)
{
    size = (size + 15) & ~15u;
    if (!kept || kept_n[k] + size > ZD_SHELF_BYTES) return NULL;
    kept_n[k] += size;
    return kept + k * ZD_SHELF_BYTES + kept_n[k] - size;
}
void zd_be_alloc_reset(uint32_t k, int wait)             /* wait: the frame's scene is closed, but the GPU still has draws that use it */
{
    if (wait) { carried_out(); sceGxmFinish(gxvi_ctx()); }
    kept_n[k] = 0;
}

static struct { int open, flat; uint32_t base, verts; } D;   /* vertices one after the other in the arena: where they start, how many */
static struct { uint32_t gen, vkey; uint8_t kind, base, bones, to_clip, flat, fixed4, bone[2]; uint32_t ofs; float hdr[3][4], uvs[2]; const void *at; } UK;  /* the uniforms made last */

/* Core 1 works out what a draw needs; telling the GPU is core 2's: draws go through a ring. The GPU's context is core 2's while a frame is open
 * and draws are under way, core 1's after carried_out(). With --split 0 core 1 does both, in the same order. */
typedef struct {
    SceGxmFragmentProgram *fp;                           /* NULL: no draw but one of the CMD_s in n */
    SceGxmVertexProgram *vp;
    const Pal *pal;
    const void *ub, *verts;                              /* uniforms, vertex stream */
    const uint16_t *idx;
    uint32_t n;                                          /* indices */
    int tex, zfunc;
    uint32_t fog;
    float test[3];
    uint8_t fk, tmode, zwrite, cull, lines;
} __attribute__((aligned(32))) Cmd;                       /* two cache lines */
_Static_assert(sizeof(Cmd) == 64, "Cmd");
enum { CMD_CLIP_OFF, CMD_CLIP, CMD_WINDOW, CMD_DONE, CMD_GRAB, CMD_BITS };   /* CMD_CLIP: the rows from tex to zfunc are drawn; CMD_WINDOW: only what lies in the quad at verts, or all again if that is NULL */
#define NCMD 1024
static Cmd ring[NCMD] __attribute__((aligned(64)));
static struct { SceGxmFragmentProgram *fp; float area; } ring_small[NCMD];      /* what may go into the small picture: the program for it, and how many times it covers the screen */
static struct { uint32_t own, told; int open; } to2 __attribute__((aligned(64)));      /* core 1's: the next place; open: a draw is there that may still grow */
static volatile uint32_t ring_in __attribute__((aligned(64))), ring_out __attribute__((aligned(64)));
static volatile int ring_asleep __attribute__((aligned(64))), ring_quit;
static int split = 1;
static SceUID ring_sema, ring_done, ring_thread;
static struct { unsigned draws, merged, us_busy; } tl2 __attribute__((aligned(64)));     /* core 2's */
static struct { int valid; Cmd c; const uint16_t *idx; uint32_t n; } C;      /* what the GPU has been told, and the draw being put together */
static void flush(void)
{
    if (C.n) {
        int r = sceGxmDraw(gxvi_ctx(), C.c.lines ? SCE_GXM_PRIMITIVE_LINES : SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, C.idx, C.n);
        if (r < 0) { static int once; if (!once++) LOG("zd_gxm: sceGxmDraw %08x\n", (unsigned)r); }
        tl2.draws++;
    }
    C.n = 0;
}
static void tell(const Cmd *c);
static void carry_out(uint32_t to)
{
    while (ring_out != to) {
        tell(&ring[ring_out % NCMD]);
        __atomic_store_n(&ring_out, ring_out + 1, __ATOMIC_RELEASE);
    }
}
static int ring_loop(SceSize n, void *a)
{
    (void)n; (void)a;
    SceUInt64 t = sceKernelGetProcessTimeWide();
    for (;;) {
        uint32_t in = __atomic_load_n(&ring_in, __ATOMIC_ACQUIRE);
        if (in != ring_out) {
            int done = !ring[(in - 1) % NCMD].fp && ring[(in - 1) % NCMD].n == CMD_DONE;      /* nothing comes after it before it is answered */
            carry_out(in);
            if (done) sceKernelSignalSema(ring_done, 1);
            continue;
        }
        tl2.us_busy += (unsigned)(sceKernelGetProcessTimeWide() - t);
        while (__atomic_load_n(&ring_in, __ATOMIC_SEQ_CST) == ring_out && !ring_quit) {
            __atomic_store_n(&ring_asleep, 1, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&ring_in, __ATOMIC_SEQ_CST) == ring_out && !ring_quit) sceKernelWaitSema(ring_sema, 1, NULL);
        }
        __atomic_store_n(&ring_asleep, 0, __ATOMIC_SEQ_CST);
        if (ring_quit) return 0;
        t = sceKernelGetProcessTimeWide();
    }
}
static void hand_over(void)
{
    if (to2.told == to2.own) return;
    to2.told = to2.own;
    __atomic_store_n(&ring_in, to2.own, __ATOMIC_SEQ_CST);
    if (!split) carry_out(to2.own);
    else if (__atomic_load_n(&ring_asleep, __ATOMIC_SEQ_CST) && __atomic_exchange_n(&ring_asleep, 0, __ATOMIC_SEQ_CST)) sceKernelSignalSema(ring_sema, 1);
}
static void close_cmd(void)
{
    if (!to2.open) return;
    to2.open = 0; to2.own++;
    if (to2.own - to2.told >= 32) hand_over();           /* not each by itself: waking core 2 costs */
}
static Cmd *next_cmd(void)
{
    close_cmd();
    if (to2.own - __atomic_load_n(&ring_out, __ATOMIC_ACQUIRE) >= NCMD) {
        hand_over();
        while (to2.own - __atomic_load_n(&ring_out, __ATOMIC_ACQUIRE) >= NCMD) sceKernelDelayThread(50);
    }
    to2.open = 1;
    return &ring[to2.own % NCMD];
}
static void finish_cmds(void)                            /* until core 2 has told the GPU all in the ring */
{
    Cmd *c = next_cmd();
    c->fp = NULL; c->n = CMD_DONE;
    close_cmd();
    hand_over();
    if (!split) return;
    SceUInt64 t = sceKernelGetProcessTimeWide();
    sceKernelWaitSema(ring_done, 1, NULL);
    S.us_tail += (unsigned)(sceKernelGetProcessTimeWide() - t);
}

static inline void set(void *ub, const Vs *v, int u, const void *f, unsigned n)     /* n: a multiple of 4 */
{
    if (v->to[u] >= 0) { float *o = (float *)ub + v->to[u]; const float *s = f; for (unsigned i = 0; i < n; i += 4) vst1q_f32(o + i, vld1q_f32(s + i)); }
    else if (v->u[u]) sceGxmSetUniformDataF(ub, v->u[u], 0, n, f);
}

static void uniforms(const ZdDraw *d, const Vs *v, const float *uvs, void *ub)
{
    static const float ONE[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    set(ub, v, U_TILE, uvs, 4);
    const float (*k)[4] = d->k ? (const float (*)[4])d->k->m : ONE;
    /* GS pixels -> the Vita's clip space; half lines of the interlaced offset are left out */
    float ox = (float)((d->xyoffset & 0xFFFF) >> 4), oy = (float)((d->xyoffset >> 32 & 0xFFFF) >> 4);
    float sc[4] = {2 / GW, -2 / GH, 1 / 16777216.f, 0}, of[4] = {-2 * ox / GW - 1, 2 * oy / GH + 1, 0, 0};
    if (d->to_clip) for (int j = 0; j < 3; j++) { of[j] += sc[j] * k[0x3C][j]; sc[j] *= k[0x3B][j]; }
    if (d->is_float) {
        float dep[4] = {0, 0, 0, 1};
        if (d->kind == ZD_SCREEN) { set(ub, v, U_M, ONE, 16); dep[3] = d->hdr[0][0] / 255; }
        else {
            set(ub, v, U_M, k[1], 16);
            dep[0] = d->hdr[2][2]; dep[1] = d->hdr[2][2] * k[5][2]; dep[2] = d->kind == ZD_FLAT;
        }
        set(ub, v, U_SCALE, sc, 4); set(ub, v, U_OFFSET, of, 4); set(ub, v, U_DEPTH, dep, 4);
        return;
    }
    float m[4][4];
    for (int c = 0; c < 4; c++) { for (int j = 0; j < 3; j++) m[c][j] = k[1 + c][j] * sc[j] + k[1 + c][3] * of[j]; m[c][3] = k[1 + c][3]; }
    set(ub, v, U_M, m, 16);
    if (d->bones > 0) set(ub, v, U_B, k[d->bone[0]], 16);
    if (d->bones > 1) set(ub, v, U_B2, k[d->bone[1]], 16);
    const float *h0 = d->hdr[0], *h1 = d->hdr[1], t = 1 / 255.f;
    float amb[4], misc[4] = {d->fixed4 ? 1 / 16.f : 1, k[0x3D][3] * t, -1, 0}, fog[4] = {0, 0, 0, 1};
    if (d->flat) { for (int j = 0; j < 4; j++) amb[j] = d->flat_c[j] * t; }
    else if (d->base == ZD_LIT) {
        for (int j = 0; j < 4; j++) amb[j] = (j < 3 ? k[0x39][j] * h0[j] + h0[3] : k[0x39][3]) * t;
        set(ub, v, U_L, k[5], 12);
        float lc[4][4];
        for (int l = 0; l < 4; l++) for (int j = 0; j < 4; j++) lc[l][j] = k[0x35 + l][j] * h1[j] * t;
        set(ub, v, U_LC, lc, 16);
    } else {
        for (int j = 0; j < 4; j++) amb[j] = (j < 3 ? k[0x39][j] * h0[j] : k[0x39][3]) * t;
        if (d->base == ZD_TINT_POINT) {
            float p[4] = {k[5][0], k[5][1], k[5][2], k[6][1]}, c[4] = {h1[0] * k[0x35][0] * t, h1[1] * k[0x35][1] * t, h1[2] * k[0x35][2] * t, k[6][2]};
            set(ub, v, U_POINT, p, 4); set(ub, v, U_POINTC, c, 4);
        }
    }
    if (d->base == ZD_LIT) { uint32_t w; memcpy(&w, &k[8][3], 4); fog[1] = fog[2] = fog[3] = (float)(w >> 4 & 255) * t; }
    else { fog[0] = k[8][3] * t; fog[1] = k[8][2] * t; fog[2] = k[8][0] * t; fog[3] = k[8][1] * t; }
    if (d->kind == ZD_ENV_NORMAL) misc[2] = 48 * t;
    if (d->kind == ZD_BEND) { for (int j = 0; j < 4; j++) amb[j] = k[0x1C][j] * t; misc[1] = 1; }
    set(ub, v, U_AMB, amb, 4); set(ub, v, U_FOGV, fog, 4); set(ub, v, U_MISC, misc, 4);
    if (d->kind == ZD_ENV_POS) {
        uint32_t w;
        memcpy(&w, &k[0x1D][1], 4);
        float sg = w & 0xFFFF ? 1 : -1, e[4][4] = {{0}};
        for (int r = 0; r < 3; r++) { e[r][0] = sg * k[0x1F + r][0]; e[r][1] = k[0x1F + r][1]; e[r][2] = k[0x1E][r]; }
        e[3][0] = k[0x1D][0];
        set(ub, v, U_E, e, 16);
    } else if (d->kind == ZD_ENV_NORMAL) {
        float e[4][4] = {{0}};
        for (int r = 0; r < 3; r++) for (int j = 0; j < 2; j++) e[r][j] = k[0x1A][j] * k[1 + r][j] + k[0x1B][j] * k[1 + r][3];
        e[3][0] = e[3][1] = 0.5f;
        set(ub, v, U_E, e, 16);
    } else if (d->kind == ZD_BEND) {                     /* clip space back to the GS's pixels, and those to the texture */
        float e[4][4] = {{0}};
        int32_t at[2];
        memcpy(at, k[0x2D], 8);
        for (int r = 0; r < 3; r++) for (int j = 0; j < 2; j++) e[r][j] = (k[0x1A][j] * k[1 + r][j] + k[0x1B][j] * k[1 + r][3]) * k[0x1E][j];
        e[3][2] = GW / 2 * k[0x1D][0]; e[3][3] = -GH / 2 * k[0x1D][1];
        e[3][0] = (ox + GW / 2 - ((float)at[0] / 16 - .5f)) * k[0x1D][0]; e[3][1] = (oy + GH / 2 - ((float)at[1] / 16 - .5f)) * k[0x1D][1];
        set(ub, v, U_E, e, 16);
    }
}

typedef struct { unsigned fk, blend, mask; int zfunc, zwrite; float test[4]; } Pass;
static uint32_t odd_blend;
static int faint = 1;                                    /* --faint 0: see FS */
static float uvs[4] = {1, 1};                            /* sheet -> tile */

/* Smoke and sparks: hundreds of batches of one sprite, each with its own matrix and all else the same. With the corners put in
 * their place here they need no constants, and are one draw. The same sums as the vertex program's. */
/* what the drawing half is doing: core 1's place, or its own if core 2 does it */
static volatile uint8_t stage_at, *at_is = &zd_at;
#define AT(x) (*at_is = (x))
static const float (*own_m)[4];                          /* a sprite's matrix, if not that of the constants */
static unsigned appended;                                /* what the last draw came to: 1 added to the open one; 0 nothing to see; else more than that */
enum { PLACES = 2048 };                                 /* meshes had 704 corners at most in all places of docs/zoe/scripts/tour.py */
static const ZdVertF *placed(const ZdDraw *d, const ZdVertF *v)
{
    static const float ONE[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    static ZdVertF out[PLACES];
    const float (*k)[4] = (const float (*)[4])d->k->m, (*m)[4] = d->kind == ZD_SCREEN ? ONE : own_m ? own_m : k + 1;
    float ox = (float)((d->xyoffset & 0xFFFF) >> 4), oy = (float)((d->xyoffset >> 32 & 0xFFFF) >> 4), da = 0, db = 0;
    float sc[3] = {2 / GW, -2 / GH, 1 / 16777216.f}, of[3] = {-2 * ox / GW - 1, 2 * oy / GH + 1, 0};
    if (d->to_clip) for (int j = 0; j < 3; j++) { of[j] += sc[j] * k[0x3C][j]; sc[j] *= k[0x3B][j]; }
    if (d->kind != ZD_SCREEN) { da = d->hdr[2][2]; db = da * k[5][2]; }
    float32x4_t c[4], s = {sc[0], sc[1], 1, 1}, o = {of[0], of[1], 0, 0};
    for (int i = 0; i < 4; i++) { float32x4_t x = vld1q_f32(m[i]); c[i] = vmlaq_n_f32(vmulq_f32(x, s), o, m[i][3]); }
    if (d->kind != ZD_FLAT && da == 0) {                 /* nearly all: the same sums in one go, and the same bits */
        const float32x4_t zs = {1, 1, sc[2], 1}, zo = {0, 0, of[2], 0};
        const float32x2_t us = vld1_f32(uvs);
        for (uint32_t i = 0; i < d->nverts; i++) {
            float32x4_t p = vld1q_f32(v[i].p), r = vmlaq_lane_f32(c[3], c[0], vget_low_f32(p), 0);
            r = vmlaq_lane_f32(r, c[1], vget_low_f32(p), 1); r = vmlaq_lane_f32(r, c[2], vget_high_f32(p), 0);
            float32x2_t uv = vld1_f32(v[i].uv), w = vget_high_f32(r);
            if (v[i].uv[2] != 1) uv = vmul_n_f32(uv, 1 / v[i].uv[2]);
            vst1q_f32(out[i].p, vmlaq_lane_f32(vmulq_f32(r, zs), zo, w, 1));     /* its fourth word is written over */
            vst1_f32(out[i].uv, vmul_f32(uv, us));
            vst1_lane_f32(&out[i].uv[2], w, 1);
            memcpy(out[i].c, v[i].c, 4);
        }
        return out;
    }
    for (uint32_t i = 0; i < d->nverts; i++) {
        float r[4], q = 1 / v[i].uv[2];
        vst1q_f32(r, vmlaq_n_f32(vmlaq_n_f32(vmlaq_n_f32(c[3], c[0], v[i].p[0]), c[1], v[i].p[1]), c[2], v[i].p[2]));
        if (d->kind == ZD_FLAT) r[2] = (r[2] + db) / (r[3] + da) * r[3];
        else if (da != 0) r[2] -= db / (r[3] + da);
        out[i].p[0] = r[0]; out[i].p[1] = r[1]; out[i].p[2] = r[2] * sc[2] + of[2] * r[3];
        out[i].uv[0] = v[i].uv[0] * q * uvs[0]; out[i].uv[1] = v[i].uv[1] * q * uvs[1]; out[i].uv[2] = r[3];
        memcpy(out[i].c, v[i].c, 4);
    }
    return out;
}

/* The pause menu's map and the menu's preview are larger than their windows and cut by SCISSOR, elsewhere that is always the whole picture.
 * The GPU's own clipping knows only tiles of 32 x 32, so the window goes into the stencil: 0 everywhere, 1 inside, and what follows is drawn
 * where it is 1. (Its mask for single pixels does nothing here: that bit is kept in depth buffers of the format DF32M, ours has a stencil.) */
enum { NO_WINDOW = 0 };
static const uint64_t WHOLE = 0x00FF000001FF0000ull;
static uint64_t window_now;                              /* core 1's: the SCISSOR of the last window, or NO_WINDOW */
static SceGxmFragmentProgram *window_fp;
static void window(uint64_t sc)
{
    const ZdVertF *q = NULL;
    if (sc != NO_WINDOW) {
        const uint32_t at = (at_v + 15) & ~15u;
        if (!window_fp || at + 4 * sizeof(ZdVertF) + 64 > end_v) return;
        const float x0 = (float)(sc & 0x7FF) * 2 / GW - 1, x1 = (float)((sc >> 16 & 0x7FF) + 1) * 2 / GW - 1;
        const float y0 = 1 - (float)(sc >> 32 & 0x7FF) * 2 / GH, y1 = 1 - (float)((sc >> 48 & 0x7FF) + 1) * 2 / GH;
        ZdVertF *o = (ZdVertF *)(void *)(arena + at);
        for (int i = 0; i < 4; i++) o[i] = (ZdVertF){.p = {i & 1 ? x1 : x0, i & 2 ? y1 : y0, 0}, .uv = {0, 0, 1}};
        q = o; at_v = at + 4 * sizeof(ZdVertF); D.open = 0;
    }
    Cmd *c = next_cmd();
    c->fp = NULL; c->n = CMD_WINDOW; c->verts = q;
    close_cmd();
    window_now = sc;
}

/* The scenes have black bars, drawn near the end over all that is there. What the last frame's bars covered is left out from the first
 * draw after the clear until they come, in whole tiles. If they do not come any more, their place is empty for one frame. */
static struct { int top, bottom, was_top, was_bottom, wanted, on; } bars = {.bottom = 544};     /* rows; the picture lies between them */
static void bars_clip(int on)
{
    Cmd *c = next_cmd();
    c->fp = NULL; c->n = on ? CMD_CLIP : CMD_CLIP_OFF; c->tex = (int)((unsigned)bars.was_top & ~31u); c->zfunc = (int)((((unsigned)bars.was_bottom + 31) & ~31u) - 1);
    close_cmd();
    bars.on = on; bars.wanted = 0;
}
static void bars_look(const ZdVertF *v, uint32_t n)       /* in clip space, quads: does one cover the picture's width at its top or bottom? */
{
    int found = 0;
    for (; n >= 4; n -= 4, v += 4) {
        const ZdVertF *a = v, *b = v + 3;                /* two corners */
        float w = a->uv[2], x0 = a->p[0], y0 = a->p[1], x1 = b->p[0], y1 = b->p[1];
        if (a->c[3] < 128 || b->c[3] < 128 || v[1].c[3] < 128 || v[2].c[3] < 128 || w <= 0 || w != b->uv[2] || x0 > -.99f * w || x1 < .99f * w || y0 < y1) continue;
        int from = (int)(272.5f - 272 * y0 / w), to = (int)(271.5f - 272 * y1 / w);     /* the rows whose middle is inside, about: tiles are 32 */
        if (from <= 0 && to < 300) { if (to > bars.top) bars.top = to; found = 1; }
        else if (to >= 543 && from > 244) { if (from < bars.bottom) bars.bottom = from; found = 1; }
    }
    if (found && bars.on) bars_clip(0);
}

/* Fire and smoke close to the eye cover the picture up to 90 times over, half a millisecond of the GPU for each. Such a run of effects goes
 * into a picture of half the size (about the size the PS2 drew), tested against the depth there is so far, and that is laid over the frame
 * once: its colour is what the layers add, its alpha how much they cover, which comes to the same. A run is held back until it ends, so it
 * is known how much it covers; one below small.from is drawn as ever. */
enum { SW = 480, SH = 272, NHELD = 256 };
static struct { float from, most, last; int tex, kept, used, look; SceGxmFragmentProgram *depth, *over; ZdVertF *quad; unsigned frames; float peak; } small = {.from = 30};     /* last: when it was looked at; look: in this frame; kept: its depth is stored */
static struct { Cmd c; SceGxmFragmentProgram *fp; } held_cmds[NHELD];
static uint32_t nheld;
static float held_area;
static struct { int on; unsigned from, to; } clip_now;
static void clip_to(int half)
{
    if (!clip_now.on) sceGxmSetRegionClip(gxvi_ctx(), SCE_GXM_REGION_CLIP_NONE, 0, 0, half ? SW - 1 : 959, half ? SH - 1 : 543);
    else if (half) sceGxmSetRegionClip(gxvi_ctx(), SCE_GXM_REGION_CLIP_OUTSIDE, 0, clip_now.from / 2 & ~31u, SW - 1, ((clip_now.to + 1) / 2 + 31 & ~31u) - 1);
    else sceGxmSetRegionClip(gxvi_ctx(), SCE_GXM_REGION_CLIP_OUTSIDE, 0, clip_now.from, 959, clip_now.to);
}
static void whole_picture_u(SceGxmFragmentProgram *fp, const SceGxmTexture *t, int depth, const SceGxmProgramParameter *u, const float *f)      /* u: its only constant, four numbers; or NULL */
{
    SceGxmContext *ctx = gxvi_ctx();
    sceGxmSetVertexProgram(ctx, vss[VS_PLACED].vp);
    sceGxmSetFragmentProgram(ctx, fp);
    void *b;
    if (u && sceGxmReserveFragmentDefaultUniformBuffer(ctx, &b) >= 0) sceGxmSetUniformDataF(b, u, 0, 4, f);
    sceGxmSetFragmentTexture(ctx, 0, t);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(ctx, depth ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontPolygonMode(ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
    sceGxmSetVertexStream(ctx, 0, small.quad);
    sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, small.quad + 4, 6);
    C.valid = 0;
}
static void whole_picture(SceGxmFragmentProgram *fp, const SceGxmTexture *t, int depth) { whole_picture_u(fp, t, depth, NULL, NULL); }
static void stencil(SceGxmStencilFunc f, SceGxmStencilOp op, unsigned ref)
{
    sceGxmSetFrontStencilRef(gxvi_ctx(), ref);
    sceGxmSetFrontStencilFunc(gxvi_ctx(), f, op, op, op, 255, 255);
}
static void window_is(const ZdVertF *q)                  /* only the pixels of this quad from now on; NULL: all */
{
    SceGxmContext *ctx = gxvi_ctx();
    if (!q) { stencil(SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, 0); return; }
    sceGxmSetVertexProgram(ctx, vss[VS_PLACED].vp);
    sceGxmSetFragmentProgram(ctx, window_fp);            /* writes no colour */
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontPolygonMode(ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
    for (unsigned in = 0; in < 2; in++) {
        stencil(SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_REPLACE, in);
        sceGxmSetVertexStream(ctx, 0, in ? q : small.quad);
        sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, small.quad + 4, 6);
    }
    stencil(SCE_GXM_STENCIL_FUNC_EQUAL, SCE_GXM_STENCIL_OP_KEEP, 1);
    C.valid = 0;
}
static int small_begin(void)
{
    SceGxmTexture t;
    if (gxvi_depth_tex(&t) < 0) return 0;
    flush();
    if (gxv_rt_begin(small.tex, 0, 0) < 0) { sceGxmSetViewport(gxvi_ctx(), 480, 480, 272, -272, 1, -1); clip_to(0); C.valid = 0; return 0; }
    sceGxmSetViewport(gxvi_ctx(), SW / 2, SW / 2, SH / 2, -(SH / 2), 1, -1);
    clip_to(1);
    whole_picture(small.depth, &t, 1);
    return 1;
}
static void small_end(void)
{
    SceGxmTexture t;
    flush();
    gxv_rt_end();
    sceGxmSetViewport(gxvi_ctx(), 480, 480, 272, -272, 1, -1);
    clip_to(0);
    if (gxvi_tex(small.tex, &t) < 0) return;
    sceGxmTextureSetMinFilter(&t, SCE_GXM_TEXTURE_FILTER_LINEAR); sceGxmTextureSetMagFilter(&t, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetUAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP); sceGxmTextureSetVAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    whole_picture(small.over, &t, 0);
}
static void small_init(void)
{
    static const char DEPTH_FS[] = "void main(float2 uv : TEXCOORD0, uniform sampler2D tex : TEXUNIT0, out float4 c : COLOR, out float d : DEPTH) { c = float4(0.0); d = tex2D(tex, uv).r; }\n";
    static const char OVER_FS[] = "half4 main(float2 uv : TEXCOORD0, uniform sampler2D tex : TEXUNIT0) : COLOR { return tex2D(tex, uv); }\n";
    static const uint16_t QI[6] = {0, 1, 2, 2, 1, 3};
    for (int i = 0; i < 4; i++) small.quad[i] = (ZdVertF){.p = {i & 1 ? 1 : -1, i & 2 ? -1 : 1, 0}, .uv = {(float)(i & 1), (float)(i >> 1), 1}};
    memcpy(small.quad + 4, QI, sizeof QI);
    if (!vertex_program(VS_PLACED)) { small.from = 0; return; }
    window_fp = fragment_program(0, B_NONE, 0, VS_PLACED);
    if (small.from <= 0) { small.from = 0; return; }
    SceGxmBlendInfo bi = {.colorMask = SCE_GXM_COLOR_MASK_R | SCE_GXM_COLOR_MASK_G | SCE_GXM_COLOR_MASK_B, .colorFunc = SCE_GXM_BLEND_FUNC_ADD, .alphaFunc = SCE_GXM_BLEND_FUNC_ADD,
        .colorSrc = SCE_GXM_BLEND_FACTOR_ONE, .colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .alphaSrc = SCE_GXM_BLEND_FACTOR_ONE, .alphaDst = SCE_GXM_BLEND_FACTOR_ZERO};
    for (int i = 0; i < 2; i++) {
        const SceGxmProgram *g = program(i ? "over" : "depth", "", 0, i ? OVER_FS : DEPTH_FS);
        SceGxmShaderPatcherId id;
        if (!g || sceGxmShaderPatcherRegisterProgram(gxvi_patcher(), g, &id) < 0 || sceGxmShaderPatcherCreateFragmentProgram(gxvi_patcher(), id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE,
            i ? &bi : NULL, vss[VS_PLACED].gxp, i ? &small.over : &small.depth) < 0) { LOG("zd_gxm: no small picture: program %d\n", i); small.from = 0; return; }
    }
    small.tex = gxv_rt_create(SW, SH, GXV_RT_DEPTH);
    if (small.tex <= 0) { LOG("zd_gxm: no small picture: %d\n", small.tex); small.from = 0; return; }
}
/* What is invisible shows the picture behind it, bent: that of the frame before, which the game copies when all but the display is drawn. Here the GPU does, into a texture of half
 * the size (about the PS2's own). That needs the depth kept, which begin() decides: so in the first two frames with such a thing nothing bends. */
static int grab_kept;                                    /* this frame's depth is */
static struct { uint32_t at, frame; int tex, bad; SceGxmFragmentProgram *fp; } grab = {.at = ~0u};      /* at: where the game has it; frame: the last one in which it copied it */
static uint32_t virus = ~0u - 8;                         /* the last frame with it */
static SceGxmFragmentProgram *own_program(const char *name, const char *fs, const SceGxmProgramParameter **u)        /* for a whole picture */
{
    SceGxmFragmentProgram *fp = NULL;
    SceGxmShaderPatcherId id;
    const SceGxmProgram *g = vss[VS_PLACED].vp ? program(name, "", 0, fs) : NULL;
    if (!g || sceGxmShaderPatcherRegisterProgram(gxvi_patcher(), g, &id) < 0 ||
        sceGxmShaderPatcherCreateFragmentProgram(gxvi_patcher(), id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, NULL, vss[VS_PLACED].gxp, &fp) < 0) { LOG("zd_gxm: no program %s\n", name); return NULL; }
    if (u) *u = sceGxmProgramFindParameterByName(g, "uStep");
    return fp;
}
static int so_far(SceGxmTexture *t, SceGxmTextureFilter f)       /* the frame's scene ends and another is open, to grab.tex: what has been drawn can be read */
{
    const int of = gxv_frame_tex();
    if (of <= 0 || gxvi_tex(of, t) < 0 || gxv_rt_begin(grab.tex, 0, 0) < 0) return 0;
    sceGxmTextureSetMinFilter(t, f); sceGxmTextureSetMagFilter(t, f);
    sceGxmTextureSetUAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP); sceGxmTextureSetVAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    return 1;
}
static void on_again(void)
{
    gxv_rt_end();
    sceGxmSetViewport(gxvi_ctx(), 480, 480, 272, -272, 1, -1);
    clip_to(0);
    C.valid = 0;
}
static void grab_now(void)
{
    SceGxmTexture t;
    if (grab.bad || !small.quad) return;
    if (!grab.fp && !(grab.fp = own_program("grab", "half4 main(float2 uv : TEXCOORD0, uniform sampler2D tex : TEXUNIT0) : COLOR { return tex2D(tex, uv); }\n", NULL))) { grab.bad = 1; return; }
    if (!so_far(&t, SCE_GXM_TEXTURE_FILTER_LINEAR)) return;
    sceGxmSetViewport(gxvi_ctx(), SW / 2, SW / 2, SH / 2, -(SH / 2), 1, -1);
    sceGxmSetRegionClip(gxvi_ctx(), SCE_GXM_REGION_CLIP_NONE, 0, 0, SW - 1, SH - 1);
    whole_picture(grab.fp, &t, 0);
    on_again();
}
/* Of each colour only the bits above a step stay. Each pixel reads itself from the frame's own memory: a tile is written back there when it is done, not before */
static void bits_now(const float *step)
{
    static SceGxmFragmentProgram *fp;
    static const SceGxmProgramParameter *u;
    static int bad;
    SceGxmTexture t;
    if (bad || !small.quad) return;
    if (!fp && (!(fp = own_program("bits", "float4 main(float2 uv : TEXCOORD0, uniform sampler2D tex : TEXUNIT0, uniform float4 uStep) : COLOR\n{\n  float4 c = tex2D(tex, uv);\n  return float4(floor(floor(c.rgb * 255.0 + 0.5) / uStep.xyz) * uStep.xyz / 255.0, c.a);\n}\n", &u)) || !u)) { bad = 1; return; }
    if (!so_far(&t, SCE_GXM_TEXTURE_FILTER_POINT)) return;
    on_again();
    const float f[4] = {step[0], step[1], step[2], 1};
    whole_picture_u(fp, &t, 0, u, f);
}
static float covers(const ZdVertF *v, const uint16_t *idx, uint32_t n)         /* corners in clip space: how many screens the triangles come to */
{
    float sum = 0;
    for (; n >= 3; n -= 3, idx += 3) {
        float a[2][8][2], q[3] = {v[idx[0]].uv[2], v[idx[1]].uv[2], v[idx[2]].uv[2]};
        if (q[0] <= 0 && q[1] <= 0 && q[2] <= 0) continue;
        if (q[0] <= 0 || q[1] <= 0 || q[2] <= 0) { sum += 2; continue; }       /* partly behind the eye: a guess */
        int k = 3, w = 0, out = 0;
        for (int i = 0; i < 3; i++) for (int j = 0; j < 2; j++) { float x = a[0][i][j] = v[idx[i]].p[j] / q[i]; out |= (x > 1) << j | (x < -1) << (2 + j); }
        for (int e = 0; e < 4 && k; e++) {
            if (!(out >> e & 1)) continue;
            int j = e & 1, m = 0;
            float s = e < 2 ? 1 : -1;
            for (int i = 0; i < k; i++) {
                const float *b = a[w][i], *c = a[w][i + 1 < k ? i + 1 : 0];
                float db = 1 - s * b[j], dc = 1 - s * c[j];
                if (db >= 0) { a[!w][m][0] = b[0]; a[!w][m++][1] = b[1]; }
                if ((db >= 0) != (dc >= 0)) { float t = db / (db - dc); a[!w][m][0] = b[0] + (c[0] - b[0]) * t; a[!w][m++][1] = b[1] + (c[1] - b[1]) * t; }
            }
            k = m; w = !w;
        }
        float two = 0;
        for (int i = 1; i + 1 < k; i++) two += (a[w][i][0] - a[w][0][0]) * (a[w][i + 1][1] - a[w][0][1]) - (a[w][i][1] - a[w][0][1]) * (a[w][i + 1][0] - a[w][0][0]);
        sum += fabsf(two);
    }
    return sum / 8;                                      /* the screen is 2 x 2 */
}
static void tell_now(const Cmd *c);
static void settle(void)                                 /* the run held back has ended */
{
    if (!nheld) return;
    uint32_t n = nheld;
    float area = held_area;
    nheld = 0; held_area = 0;
    if (area > small.most) small.most = area;
    int go = area >= small.from && small.kept && small.used < 2 && small_begin();
    for (uint32_t i = 0; i < n; i++) {
        if (go) held_cmds[i].c.fp = held_cmds[i].fp;
        tell_now(&held_cmds[i].c);
    }
    if (go) { small_end(); small.used++; small.frames++; }
}
static void tell(const Cmd *c)                           /* core 2, or core 1 with --split 0 */
{
    uint32_t i = (uint32_t)(c - ring);
    if (c->fp && ring_small[i].fp) {
        if (nheld == NHELD) settle();
        held_cmds[nheld].c = *c; held_cmds[nheld++].fp = ring_small[i].fp;
        held_area += ring_small[i].area;
        return;
    }
    settle();
    tell_now(c);
}
static void tell_now(const Cmd *c)
{
    SceGxmContext *ctx = gxvi_ctx();
    const Cmd *o = &C.c;
    if (!c->fp) {
        flush();
        if (c->n == CMD_DONE) C.valid = 0;
        else if (c->n == CMD_WINDOW) window_is(c->verts);
        else if (c->n == CMD_GRAB) grab_now();
        else if (c->n == CMD_BITS) bits_now(c->test);
        else { clip_now.on = c->n == CMD_CLIP; clip_now.from = (unsigned)c->tex; clip_now.to = (unsigned)c->zfunc; clip_to(0); }
        return;
    }
    int all = !C.valid, fp = all || o->fp != c->fp, vp = all || o->vp != c->vp, par = fp || o->fog != c->fog || memcmp(o->test, c->test, sizeof c->test),
        tex = c->tex && (fp || o->tex != c->tex || o->pal != c->pal || o->tmode != c->tmode), ub = c->ub && (vp || o->ub != c->ub);
    int same = !(vp || par || tex || ub || o->tex != c->tex || o->zfunc != c->zfunc || o->zwrite != c->zwrite || o->cull != c->cull || o->lines != c->lines);
    if (same && C.n && o->verts == c->verts && C.idx + C.n == c->idx) { C.n += c->n; tl2.merged++; return; }
    flush();
    if (vp) sceGxmSetVertexProgram(ctx, c->vp);
    if (fp) sceGxmSetFragmentProgram(ctx, c->fp);
    if (par) {
        void *b;
        if ((fss[c->fk].fog || fss[c->fk].test) && sceGxmReserveFragmentDefaultUniformBuffer(ctx, &b) >= 0) {
            float fog[4] = {(float)(c->fog & 255) / 255, (float)(c->fog >> 8 & 255) / 255, (float)(c->fog >> 16 & 255) / 255, 0}, test[4] = {c->test[0], c->test[1], c->test[2], 0};
            if (fss[c->fk].fog) sceGxmSetUniformDataF(b, fss[c->fk].fog, 0, 4, fog);
            if (fss[c->fk].test) sceGxmSetUniformDataF(b, fss[c->fk].test, 0, 4, test);
        }
    }
    if (tex) {
        SceGxmTexture g;
        if (gxvi_tex(c->tex, &g) == 0) {
            /* GS wrap: 0 repeat, 1 clamp, 2 clamp to a region, 3 repeat a region; bit 4 of tmode: filtered */
            static struct { SceGxmTexture from, g; const Pal *pal; int tmode; } kept_g[512];
            uint32_t m = ((uint32_t)c->tex * 0x9E3779B1u ^ (uint32_t)(uintptr_t)c->pal * 0x85EBCA6Bu ^ (uint32_t)c->tmode * 0xC2B2AE35u) >> 23;
            if (kept_g[m].pal != c->pal || kept_g[m].tmode != c->tmode || memcmp(&kept_g[m].from, &g, sizeof g)) {
                kept_g[m].from = g; kept_g[m].pal = c->pal; kept_g[m].tmode = c->tmode;
                static const SceGxmTextureAddrMode A[4] = {SCE_GXM_TEXTURE_ADDR_REPEAT, SCE_GXM_TEXTURE_ADDR_CLAMP, SCE_GXM_TEXTURE_ADDR_CLAMP, SCE_GXM_TEXTURE_ADDR_REPEAT};
                SceGxmTextureFilter f = c->tmode & 16 ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT;
                sceGxmTextureSetMinFilter(&g, f); sceGxmTextureSetMagFilter(&g, f);
                if (c->pal) sceGxmTextureSetPalette(&g, pal_mem[c->pal - pals]);
                sceGxmTextureSetUAddrMode(&g, A[c->tmode & 3]); sceGxmTextureSetVAddrMode(&g, A[c->tmode >> 2 & 3]);
                kept_g[m].g = g;
            }
            sceGxmSetFragmentTexture(ctx, fss[c->fk].unit, &kept_g[m].g);
        }
    }
    if (all || o->zfunc != c->zfunc) sceGxmSetFrontDepthFunc(ctx, (SceGxmDepthFunc)c->zfunc);
    if (all || o->zwrite != c->zwrite) sceGxmSetFrontDepthWriteEnable(ctx, c->zwrite ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED);
    if (all || o->cull != c->cull) sceGxmSetCullMode(ctx, c->cull ? SCE_GXM_CULL_CW : SCE_GXM_CULL_NONE);
    if (all || o->lines != c->lines) sceGxmSetFrontPolygonMode(ctx, c->lines ? SCE_GXM_POLYGON_MODE_LINE : SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
    if (ub) sceGxmSetVertexDefaultUniformBuffer(ctx, c->ub);
    if (all || o->verts != c->verts) sceGxmSetVertexStream(ctx, 0, c->verts);
    const void *was = o->ub;
    C.c = *c; C.valid = 1; C.idx = c->idx; C.n = c->n;
    if (!c->ub && !vp) C.c.ub = was;
}

static uint32_t frame_pass;                              /* the main-loop pass the frame was queued in */
static void halves_look(void)                            /* the frame is complete: was only one half of a movie drawn? */
{
    if ((halves.asked || halves.came) && halves.drawn != 3 && halves.told++ < 40)
        LOG("zd_gxm: a movie's halves at pass %llu: drawn %u of 3, came %u, asked for %u, out of view %u at %.2f %.2f (pictures %u, %u), put aside %u times, last by %x %x %ux%u at %u,%u, %u bytes: %08x\n", 
            (unsigned long long)frame_pass, halves.drawn, halves.came, halves.asked, halves.away, (double)halves.y[0], (double)halves.y[1], (unsigned)halves.n[0], (unsigned)halves.n[1], halves.gone, (unsigned)halves.why.bp, (unsigned)halves.why.psm, (unsigned)halves.why.w,
            (unsigned)halves.why.h, (unsigned)halves.why.x, (unsigned)halves.why.y, (unsigned)halves.why.n, (unsigned)halves.why.first);
    halves.came = halves.asked = halves.away = halves.drawn = halves.gone = 0;
}
static void one_pass(const ZdDraw *d, Vs *v, unsigned vkey, int tex, const Pal *pal, const Pass *p, const void *verts, const uint16_t *idx)
{
    AT(ZD_AT_STATE);
    SceGxmFragmentProgram *fp = fragment_program(p->fk, p->blend, p->mask, vkey);
    if (!fp) { S.no_program++; return; }
    if (d->scissor != (window_now ? window_now : WHOLE)) window(d->scissor == WHOLE ? NO_WINDOW : d->scissor);
    if (d->nidx % (d->lines ? 2 : 3)) {                  /* most likely what crashed the GPU, and the console with it, on 2026-12-28 */
        static int once;
        if (!once++) LOG("zd_gxm: %u indices for %s, kind %d: left out\n", (unsigned)d->nidx, d->lines ? "lines" : "triangles", d->kind);
        S.skipped++;
        return;
    }
    uint32_t size = d->is_float ? sizeof(ZdVertF) : sizeof(ZdVertI);
    if (!d->fixed && (at_v + size * d->nverts + 64 > end_v || at_i + 2 * d->nidx > end_i)) { S.skipped++; return; }
    if (vkey != VS_PLACED && !(UK.gen == d->const_gen && UK.vkey == vkey && UK.kind == d->kind && UK.base == d->base && UK.to_clip == d->to_clip && UK.flat == d->flat && UK.fixed4 == d->fixed4 &&
        UK.bone[0] == d->bone[0] && UK.bone[1] == d->bone[1] && UK.ofs == (uint32_t)(d->xyoffset ^ d->xyoffset >> 20) && !memcmp(UK.hdr, d->hdr, d->is_float ? 48 : 32) && UK.uvs[0] == uvs[0] && UK.uvs[1] == uvs[1] && d->kind != ZD_SCREEN)) {
        if (at_i + 2 * d->nidx + v->size > end_i) { S.skipped++; return; }
        AT(ZD_AT_UNIFORMS);
        end_i -= v->size;                                /* from the end of the indices' memory down */
        uniforms(d, v, uvs, arena + end_i);
        AT(ZD_AT_STATE);
        UK.at = arena + end_i;
        UK.gen = d->const_gen; UK.vkey = vkey; UK.kind = d->kind; UK.base = d->base; UK.to_clip = d->to_clip; UK.flat = d->flat; UK.fixed4 = d->fixed4;
        UK.bone[0] = d->bone[0]; UK.bone[1] = d->bone[1]; UK.ofs = (uint32_t)(d->xyoffset ^ d->xyoffset >> 20);
        memcpy(UK.hdr, d->hdr, 48); memcpy(UK.uvs, uvs, 8);
    }
    if (tex && (p->fk & 1)) { if (tex == halves.h[0]) halves.drawn |= 1; if (tex == halves.h[1]) halves.drawn |= 2; }
    Cmd *c = next_cmd();
    c->fp = fp; c->vp = v->vp; c->pal = pal; c->ub = vkey == VS_PLACED ? NULL : UK.at; c->n = d->nidx;
    c->tex = p->fk & 1 ? tex : 0; c->zfunc = p->zfunc; c->fog = (uint32_t)d->fogcol & 0xFFFFFF; memcpy(c->test, p->test, sizeof c->test);
    uint32_t at = to2.own % NCMD;
    ring_small[at].fp = small.look && !window_now && d->kind == ZD_FLAT_CLIP && vkey == VS_PLACED && !d->lines && !p->zwrite && (p->mask & 1) && (p->blend == B_LERP || p->blend == B_ADD) ?
        fragment_program(p->fk, p->blend == B_LERP ? B_LERP_SMALL : B_ADD_SMALL, 3, vkey) : NULL;
    if (ring_small[at].fp) ring_small[at].area = covers(verts, idx, d->nidx);
    c->fk = (uint8_t)p->fk; c->tmode = (uint8_t)((d->clamp & 15) | (d->tex1 >> 5 & 1) << 4); c->zwrite = (uint8_t)p->zwrite; c->cull = d->cull ? 1 : 0; c->lines = d->lines;
    if (d->fixed) { c->verts = verts; c->idx = idx; AT(ZD_AT_DRAW); return; }
    AT(ZD_AT_COPY);
    if (!D.open || D.flat != d->is_float || D.verts + d->nverts > 65000) {
        D.open = 1; D.flat = d->is_float; D.verts = 0;
        D.base = at_v = (at_v + 15) & ~15u;
    }
    c->verts = arena + D.base; c->idx = (const uint16_t *)(const void *)(arena + at_i);
    memcpy(arena + at_v, verts, size * d->nverts);
    uint16_t *o = (uint16_t *)(void *)(arena + at_i);
    for (uint32_t i = 0; i < d->nidx; i++) o[i] = (uint16_t)(idx[i] + D.verts);
    at_v += size * d->nverts; at_i += 2 * d->nidx;
    D.verts += d->nverts;
    appended++;
    AT(ZD_AT_DRAW);
}

/* Smoke is one round texture on hundreds of squares over each other, and a third of it, the rim, has alpha 0. An outline of eight corners
 * round what is not 0, found once for each texture and palette, is drawn instead of the square. The fainter the smoke, the smaller: the GS
 * cuts texture alpha * colour alpha / 128 to a whole number, so where the texture has less than 128 / the colour's there is nothing. The rings
 * of an explosion are parts of a sheet, up to ten layers of them over the whole picture, and empty in the middle: their outline has a hole. */
typedef struct { int use; float in[4], st[16][2]; } Outline;    /* use: 0 or the number of corners; in: left, top, right, bottom of the part; st: within it, the hole's from 8 on */
typedef struct { uint64_t tex; uint32_t ver, pkey, pver; float in[4]; Outline o[16]; } Outlines;      /* for each step of least_of() */
static const uint8_t STEP[16] = {1, 2, 3, 4, 6, 8, 11, 16, 22, 32, 43, 64, 80, 96, 112, 128};
static int least_of(int a)                               /* what the texture's alpha has to be for a colour alpha of a: at least this, as a step */
{
    int need = a > 0 ? (127 + a) / a : 128, i = 15;
    while (STEP[i] > need) i--;
    return i;
}
static Outlines outlines[64];                            /* one stays as it is until begin() */
static uint8_t outline_of[256];                          /* 1 + which */
static uint32_t noutline, outlines_new;                  /* outlines_new: in this frame */
typedef struct { float l, e, u, b, x_y_min, x_y_max, xmy_max, ymx_max, hole; } Seen;      /* in texels: from l to e, from u to b, and across */
static float less(float a, float b) { return a < b ? a : b; }
static float more(float a, float b) { return a > b ? a : b; }

static void outline_make(Outline *o, const Seen *s, const float *in, float x0, float y0, float x1, float y1)
{
    float l = s->l, e = s->e, u = s->u, b = s->b, cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hole = sqrtf(s->hole);
    o->use = 0; memcpy(o->in, in, 16);
    if (l >= e) return;
    const float q[8][2] = {{s->x_y_min - u, u}, {s->xmy_max + u, u}, {e, e - s->xmy_max}, {e, s->x_y_max - e}, {s->x_y_max - b, b}, {b - s->ymx_max, b}, {l, s->ymx_max + l}, {l, s->x_y_min - l}};
    float area = 0, inner = 0, all = (x1 - x0) * (y1 - y0), way[8][2];
    int round = 1;                                       /* the middle lies inside, and so the hole */
    for (int i = 0; i < 8; i++) {
        const float *m = q[i], *n = q[(i + 1) & 7];
        float dx = m[0] - cx, dy = m[1] - cy, d = sqrtf(dx * dx + dy * dy);
        area += (m[0] * n[1] - n[0] * m[1]) / 2;
        if (d <= hole || dx * (n[1] - cy) - dy * (n[0] - cx) < 0) round = 0;
        way[i][0] = d > 0 ? cx + dx / d * hole : cx; way[i][1] = d > 0 ? cy + dy / d * hole : cy;
        o->st[i][0] = (m[0] - x0) / (x1 - x0); o->st[i][1] = (m[1] - y0) / (y1 - y0);
    }
    for (int i = 0; i < 8; i++) {
        inner += (way[i][0] * way[(i + 1) & 7][1] - way[(i + 1) & 7][0] * way[i][1]) / 2;
        o->st[8 + i][0] = (way[i][0] - x0) / (x1 - x0); o->st[8 + i][1] = (way[i][1] - y0) / (y1 - y0);
    }
    if (area < 0) area = -area;
    if (inner < 0) inner = -inner;
    if (!round || inner < .08f * all) inner = 0;
    o->use = area - inner < .92f * all ? inner > 0 ? 16 : 8 : 0;
}
static const Outline *outline(uint64_t tex0, ZdRect r, const Tx *t, const Pal *pal, int least, const float *in)
{
    static uint8_t texels[2][128 * 128];                 /* an explosion's sheets come in turns */
    static struct { uint64_t tex; uint32_t ver; } is[2];
    static int last;
    int p8 = (tex0 >> 20 & 63) == 0x13;
    if (r.x || r.y || r.part) return NULL;
    r.h = 1u << (tex0 >> 30 & 15);                       /* all of it: r has only the lines that this draw reaches */
    if (!pal || !(p8 || (tex0 >> 20 & 63) == 0x14) || r.w > 128 || r.h > 128) return NULL;
    uint32_t w[4], at;
    memcpy(w, in, 16);
    at = ((uint32_t)(t->key ^ t->key >> 32) * 0x9E3779B1u ^ (t->ver + pal->ver) * 0x85EBCA6Bu ^ pal->key * 0xC2B2AE35u ^ (w[0] + 3 * w[1] + 5 * w[2] + 7 * w[3]) * 0x27D4EB2Fu) >> 24;
    Outlines *o;
    for (int i = 0; i < 8 && outline_of[at]; i++, at = (at + 1) & 255) {
        o = outlines + outline_of[at] - 1;
        if (o->tex == t->key && o->ver == t->ver && o->pkey == pal->key && o->pver == pal->ver && !memcmp(o->in, in, 16)) return o->o[least].use ? o->o + least : NULL;
    }
    if (noutline == 64 || outlines_new == 2) return NULL;      /* each takes a while: the square will do until the next frame */
    outlines_new++;
    o = outlines + noutline++;
    outline_of[at] = (uint8_t)noutline;
    o->tex = t->key; o->ver = t->ver; o->pkey = pal->key; o->pver = pal->ver; memcpy(o->in, in, 16);
    uint32_t c[256];
    uint8_t step[256];                                   /* a texel of this colour is seen up to this step: 1 + it, 0 never */
    zd_palette(tex0, c);
    for (int i = 0; i < (p8 ? 256 : 16); i++) for (step[i] = 0; step[i] < 16 && c[i] >> 24 >= STEP[step[i]];) step[i]++;
    int k = is[0].tex == t->key && is[0].ver == t->ver ? 0 : is[1].tex == t->key && is[1].ver == t->ver ? 1 : -1;
    if (k < 0) { k = !last; zd_tex_read(tex0, r, texels[k], p8 ? r.w : r.w / 2); is[k].tex = t->key; is[k].ver = t->ver; }
    last = k;
    const uint8_t *px = texels[k];
    float x0 = in[0] * (float)r.w, y0 = in[1] * (float)r.h, x1 = in[2] * (float)r.w, y1 = in[3] * (float)r.h, cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
    Seen seen[16];
    for (int i = 0; i < 16; i++) seen[i] = (Seen){x1, x0, y1, y0, 1e9f, -1e9f, -1e9f, -1e9f, 1e9f};
    for (int y = (int)y0 - 1; (float)y <= y1; y++) {
        float b0 = more((float)y - .5f, y0), b1 = less((float)y + 1.5f, y1), dy = more(more(b0 - cy, cy - b1), 0);    /* filtering spreads it by a texel, and round the edges */
        if (b0 >= b1) continue;
        for (int x = (int)x0 - 1; (float)x <= x1; x++) {
            uint32_t n = ((uint32_t)y & (r.h - 1)) * r.w + ((uint32_t)x & (r.w - 1)), i = p8 ? px[n] : px[n / 2] >> 4 * (n & 1) & 15;
            if (!step[i]) continue;
            float a0 = more((float)x - .5f, x0), a1 = less((float)x + 1.5f, x1), dx = more(more(a0 - cx, cx - a1), 0);
            if (a0 >= a1) continue;
            Seen *s = seen + step[i] - 1;
            s->l = less(s->l, a0); s->e = more(s->e, a1); s->u = less(s->u, b0); s->b = more(s->b, b1);
            s->x_y_max = more(s->x_y_max, a1 + b1); s->x_y_min = less(s->x_y_min, a0 + b0); s->xmy_max = more(s->xmy_max, a1 - b0); s->ymx_max = more(s->ymx_max, b1 - a0);
            s->hole = less(s->hole, dx * dx + dy * dy);
        }
    }
    for (int i = 15; i >= 0; i--) {                      /* what is seen at a step is seen at those before it, too */
        Seen *s = seen + i, *n = s + 1;
        if (i < 15) {
            s->l = less(s->l, n->l); s->e = more(s->e, n->e); s->u = less(s->u, n->u); s->b = more(s->b, n->b);
            s->x_y_max = more(s->x_y_max, n->x_y_max); s->x_y_min = less(s->x_y_min, n->x_y_min); s->xmy_max = more(s->xmy_max, n->xmy_max); s->ymx_max = more(s->ymx_max, n->ymx_max);
            s->hole = less(s->hole, n->hole);
        }
        outline_make(o->o + i, s, in, x0, y0, x1, y1);
    }
    static int told;
    if (told++ < 40) LOG("zd_gxm: outlines of %04x, %ux%u from %d,%d: corners", (unsigned)(tex0 & 0x3FFF), (unsigned)(x1 - x0), (unsigned)(y1 - y0), (int)x0, (int)y0);
    if (told <= 40) { for (int i = 0; i < 16; i++) LOG(" %d", o->o[i].use); LOG("\n"); }
    return o->o[least].use ? o->o + least : NULL;
}
static const uint16_t OUTLINE_I[18] = {0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 5, 0, 5, 6, 0, 6, 7};
static const uint16_t RING_I[48] = {0, 1, 8, 8, 1, 9, 1, 2, 9, 9, 2, 10, 2, 3, 10, 10, 3, 11, 3, 4, 11, 11, 4, 12, 4, 5, 12, 12, 5, 13, 5, 6, 13, 13, 6, 14, 6, 7, 14, 14, 7, 15, 7, 0, 15, 15, 0, 8};
static uint32_t outline_n(const Outline *o, const uint16_t **i) { *i = o->use == 16 ? RING_I : OUTLINE_I; return o->use == 16 ? 48 : 18; }
static const ZdVertF *cut(const Outline *o, const ZdVertF *v)     /* a placed square, either way round, of which three corners are looked at: its outline */
{
    static ZdVertF out[16];
    float32x4_t a = vsetq_lane_f32(v[0].uv[2], vld1q_f32(v[0].p), 3), ex = vsubq_f32(vsetq_lane_f32(v[1].uv[2], vld1q_f32(v[1].p), 3), a), ey = vsubq_f32(vsetq_lane_f32(v[2].uv[2], vld1q_f32(v[2].p), 3), a);
    int fx = v[0].uv[0] > v[1].uv[0], fy = v[0].uv[1] > v[2].uv[1];
    float s0 = o->in[0], t0 = o->in[1], sw = o->in[2] - s0, th = o->in[3] - t0;
    for (int i = 0; i < o->use; i++) {
        float s = o->st[i][0], t = o->st[i][1];
        float32x4_t p = vmlaq_n_f32(vmlaq_n_f32(a, ex, fx ? 1 - s : s), ey, fy ? 1 - t : t);
        vst1q_f32(out[i].p, p);
        out[i].uv[0] = s0 + s * sw; out[i].uv[1] = t0 + t * th; vst1q_lane_f32(&out[i].uv[2], p, 3);
        memcpy(out[i].c, v[0].c, 4);
    }
    return out;
}
static const Outline *outlined;                          /* the last draw's */

/* The rows of the bars that are not whole tiles: the nearest depth there, so that what is tested against it does not come through. */
static void bars_near(const ZdDraw *like)
{
    static const uint16_t QI[12] = {0, 1, 2, 2, 1, 3, 4, 5, 6, 6, 5, 7};
    Vs *v = vertex_program(VS_PLACED);
    if (!v) return;
    ZdVertF q[8];
    memset(q, 0, sizeof q);
    float y[4] = {1, 1 - (float)bars.was_top / 272, 1 - (float)bars.was_bottom / 272, -1};
    for (int i = 0; i < 8; i++) { q[i].p[0] = i & 1 ? 1 : -1; q[i].p[1] = y[i >> 1]; q[i].p[2] = 1; q[i].uv[2] = 1; }
    ZdDraw d = *like;
    d.kind = d.base = ZD_FLAT; d.is_float = 1; d.lines = d.fixed = d.cull = 0; d.nverts = 8; d.nidx = 12;
    Pass p;
    memset(&p, 0, sizeof p);
    p.zfunc = SCE_GXM_DEPTH_FUNC_ALWAYS; p.zwrite = 1;
    one_pass(&d, v, VS_PLACED, 0, NULL, &p, q, QI);
}

/* GCC makes four comparisons of the VFP of vcgtq_f32 (03-performance.md) */
static inline uint32x4_t above_0(float32x4_t v) { uint32x4_t r; __asm__("vcgt.f32 %q0, %q1, #0" : "=w"(r) : "w"(v)); return r; }
/* Is all of it beyond one edge of the picture, or behind the eye? A tenth of the models' groups and more than half of the effects are. An edge
 * is a plane through the eye: a corner is beyond it if x > w, -x > w, y > w or -y > w. Of a model only the box round it is looked at. */
static uint32_t draw_from;                               /* --draw-from: a test gets to its place sooner */
static int cull = 1, gone;                               /* gone: the last draw was left out for that */
static int away(const ZdDraw *d, const void *verts)
{
    static struct { uint32_t gen, ofs; const ZdConst *k; int to_clip; float32x4_t p[4], a[3]; } B;      /* the four edges, for the matrix in use */
    const float (*k)[4] = (const float (*)[4])d->k->m, (*m)[4] = own_m ? own_m : k + 1;
    uint32_t ofs = (uint32_t)(d->xyoffset ^ d->xyoffset >> 20);
    float32x4_t own[4], *p = own;
    int kept = d->fixed && !own_m;
    if (!kept || B.gen != d->const_gen || B.ofs != ofs || B.k != d->k || B.to_clip != d->to_clip) {
        float ox = (float)((d->xyoffset & 0xFFFF) >> 4), oy = (float)((d->xyoffset >> 32 & 0xFFFF) >> 4), sx = 2 / GW, sy = -2 / GH, x0 = -2 * ox / GW - 1, y0 = 2 * oy / GH + 1;
        if (d->to_clip) { x0 += sx * k[0x3C][0]; y0 += sy * k[0x3C][1]; sx *= k[0x3B][0]; sy *= k[0x3B][1]; }
        const float N = .99f;                            /* a little beyond: lines have a width */
        const float32x4_t s = {N * sx, -N * sx, N * sy, -N * sy}, o = {N * x0 - 1, -N * x0 - 1, N * y0 - 1, -N * y0 - 1};
        if (kept) { B.gen = d->const_gen; B.ofs = ofs; B.k = d->k; B.to_clip = d->to_clip; p = B.p; }
        for (int i = 0; i < 4; i++) {
            float32x4_t c = vld1q_f32(m[i]);
            float32x2_t xy = vget_low_f32(c);
            p[i] = vmlaq_lane_f32(vmulq_f32(vcombine_f32(vdup_lane_f32(xy, 0), vdup_lane_f32(xy, 1)), s), o, vget_high_f32(c), 1);
            if (kept && i < 3) B.a[i] = vabsq_f32(p[i]);
        }
    }
    uint32x4_t out;
    if (kept) {
        p = B.p;
        const float *b = d->box;
        const float t = d->fixed4 ? 1 / 16.f : 1;
        float32x4_t c = vmulq_n_f32(p[0], b[0]), h = vmulq_n_f32(B.a[0], b[3]);
        c = vmlaq_n_f32(vmlaq_n_f32(c, p[1], b[1]), p[2], b[2]); h = vmlaq_n_f32(vmlaq_n_f32(h, B.a[1], b[4]), B.a[2], b[5]);
        out = above_0(vmlaq_n_f32(p[3], vsubq_f32(c, h), t));
    } else {
        const ZdVertF *v = verts;
        out = vdupq_n_u32(~0u);
        for (uint32_t i = 0; i < d->nverts; i++) out = vandq_u32(out, above_0(vmlaq_n_f32(vmlaq_n_f32(vmlaq_n_f32(p[3], p[0], v[i].p[0]), p[1], v[i].p[1]), p[2], v[i].p[2])));
    }
    uint32x2_t any = vorr_u32(vget_low_u32(out), vget_high_u32(out));
    return vget_lane_u32(vpmax_u32(any, any), 0) != 0;
}

/* What a draw needs of the GS's memory: looked up on core 1, where that is as the draw has to see it. */
typedef struct { int tex, turned; const Pal *pal; const Outline *out; float uvs[2]; int within; } Found;      /* turned: the second corner is below the first, not beside it. within: no coordinate lies outside */
static void look_round(const ZdDraw *d, const ZdVertF *v, ZdRect r, const Tx *t, Found *f)     /* a square, upright in its texture: what of it is to be seen? */
{
    if (v[0].uv[2] != 1) return;
    if ((d->prim & 7) == 6) { if (v[0].uv[0] == v[1].uv[0] || v[0].uv[1] == v[2].uv[1]) return; }
    else {
        for (int i = 1; i < 4; i++) if (v[i].uv[2] != 1 || memcmp(v[i].c, v[0].c, 4)) return;
        f->turned = v[0].uv[0] == v[1].uv[0];
        const ZdVertF *x = v + 1 + f->turned, *y = v + 2 - f->turned;
        if (x->uv[1] != v[0].uv[1] || y->uv[0] != v[0].uv[0] || v[3].uv[0] != x->uv[0] || v[3].uv[1] != y->uv[1] || x->uv[0] == v[0].uv[0] || y->uv[1] == v[0].uv[1]) return;
        for (int k = 0; k < 3; k++) {
            float a = v[0].p[k], b = v[1].p[k], c = v[2].p[k], off = b + c - a - v[3].p[k];
            if (fabsf(off) > 1e-3f * (fabsf(b - a) + fabsf(c - a)) + 1e-5f * fabsf(a)) return;
        }
    }
    float in[4] = {v[0].uv[0], v[0].uv[1], v[3].uv[0], v[3].uv[1]};
    for (int k = 0; k < 2; k++) if (in[k] > in[k + 2]) { float x = in[k]; in[k] = in[k + 2]; in[k + 2] = x; }
    float w = in[2] - in[0], h = in[3] - in[1];          /* all of it or a step of a sheet; others move on in every frame */
    if (w <= 0 || h <= 0 || in[0] < 0 || in[1] < 0 || in[2] > 1 || in[3] > 1 || 1 / w != floorf(1 / w) || 1 / h != floorf(1 / h) || in[0] / w != floorf(in[0] / w) || in[1] / h != floorf(in[1] / h)) return;
    int lo, hi;
    zd_alphas(d, v, &lo, &hi);
    f->out = outline(d->tex0, r, t, f->pal, least_of(hi), in);
}
enum { BEFORE = 1 << 30 };                               /* for Found.tex: which buffer that is, only core 2 knows, when it draws */
static int behind_on = 1;
static int find(const ZdDraw *d, const void *verts, Found *f)        /* 0: not to be drawn */
{
    memset(f, 0, sizeof *f);
    if (d->kind == ZD_BEND_EDGE) { S.skipped++; return 0; }      /* never seen */
    if (!(d->prim & 0x10)) return 1;
    if (d->kind == ZD_BEND) {
        if ((d->tex0 & 0x3FFF) != grab.at || S.frames - grab.frame > 1 || grab.tex <= 0) { S.skipped++; return 0; }
        f->tex = grab.tex; f->within = 1; f->uvs[0] = f->uvs[1] = 1;
        return 1;
    }
    if ((d->tex0 & 0x3FFF) < 0x1000) {                   /* blur and trails: the picture before this one, whole */
        if (!behind_on || (d->tex0 & 0x3F00000) || (d->tex0 & 0x7FF) || (d->tex0 >> 5 & 0x1FF) == (d->frame & 0x1FF)) { S.skipped++; return 0; }
        f->tex = BEFORE; f->uvs[0] = f->uvs[1] = 1;
        return 1;
    }
    ZdRect r = zd_tex_rect(d, verts);
    uint32_t th = 1u << (d->tex0 >> 30 & 15);
    int tiled = (d->clamp >> 2 & 3) == 3 || r.part;
    f->uvs[0] = (float)(1u << (d->tex0 >> 26 & 15)) / (float)r.w; f->uvs[1] = tiled ? (float)th / (float)r.h : 1;
    zd_at = ZD_AT_TEXTURE;
    const Tx *t = texture(d->tex0, r, tiled);
    if (!t) { S.skipped++; return 0; }
    f->tex = t->h; f->within = r.part == 2;
    zd_at = ZD_AT_PALETTE;
    if ((d->tex0 >> 20 & 63) >= 0x13 && !(f->pal = palette(d->tex0))) { S.skipped++; return 0; }
    if (d->kind == ZD_FLAT_CLIP && d->nidx == 6 && d->nverts == 4 && f->pal && (d->tex0 >> 34 & 1) && f->uvs[0] == 1 && f->uvs[1] == 1 && zd_unseen(d, 0, 0)) look_round(d, verts, r, t, f);      /* alpha 0 changes nothing */
    return 1;
}
static int beyond(const ZdDraw *d, const void *verts)
{
    AT(ZD_AT_AWAY);
    gone = cull && d->k && d->kind != ZD_SCREEN && (d->is_float ? d->nverts <= 64 : d->fixed && d->box) && away(d, verts);
    S.away += (unsigned)gone;
    return gone;
}
/* Heat haze is the picture before, drawn again as 256 lines, each moved to a side by its own; trails are lines of it, too. One line is one row of the GS's picture, but the
 * screen here has more rows than that, and half of them stayed empty: so each becomes a strip as high as such a row. v: placed */
enum { ROWS = 400 };
static const ZdVertF *rows_of(ZdDraw *d, const ZdVertF *v, const uint16_t **idx)
{
    static ZdVertF out[4 * ROWS];
    static uint16_t ix[6 * ROWS];
    static const uint16_t QI[6] = {0, 1, 2, 2, 1, 3};
    uint32_t n = 0;
    for (uint32_t i = 0; i + 1 < d->nidx && n < ROWS; i += 2, n++) {
        ZdVertF *q = out + 4 * n;
        q[0] = q[2] = v[(*idx)[i]]; q[1] = q[3] = v[(*idx)[i + 1]];
        int up = fabsf(q[1].p[1] - q[0].p[1]) * GH > fabsf(q[1].p[0] - q[0].p[0]) * GW;      /* a steep line is a column wide instead */
        for (int k = 2; k < 4; k++) {
            if (up) { q[k].p[0] += 2 / GW * q[k].uv[2]; q[k].uv[0] += 1.f / 512; }
            else { q[k].p[1] -= 2 / GH * q[k].uv[2]; q[k].uv[1] += 1.f / 256; }
        }
        for (int k = 0; k < 6; k++) ix[6 * n + (uint32_t)k] = (uint16_t)(4 * n + QI[k]);
    }
    d->lines = 0; d->nverts = 4 * n; d->nidx = 6 * n;
    *idx = ix;
    return out;
}
static void lay(ZdDraw *d, const Found *f, const void *verts, const uint16_t *idx)       /* all the rest: d is written to */
{
    appended = 0; outlined = NULL;
    const uint32_t part = (uint32_t)(d->frame >> 32) & 0xFFFFFF;
    if (part && part != 0xFFFFFF && d->kind == ZD_FLAT && d->nverts == 4 && !(d->prim & 0x50)) {       /* the virus: a black sheet over the picture that leaves the upper bits of each colour as they are. Written whole it was a black screen for a second */
        virus = S.frames;
        if (!grab_kept || grab.tex <= 0) return;         /* from the next frame on */
        Cmd *c = next_cmd();
        c->fp = NULL; c->n = CMD_BITS;
        for (int i = 0; i < 3; i++) c->test[i] = (float)(256 - (part >> 8 * i & 255));
        close_cmd();
        return;
    }
    int tex = f->tex;
    if (tex == BEFORE) {
        tex = gxv_shown_tex(); d->clamp = 5; S.behind++;
    }
    if (f->within) d->clamp = 5;                         /* the GPU repeats only powers of two */
    AT(ZD_AT_DRAW);
    unsigned colour = d->kind == ZD_BEND ? 2 : d->flat ? 3 : d->base == ZD_LIT ? 0 : d->base == ZD_TINT ? 1 : 2;
    unsigned vkey = d->is_float ? (d->kind == ZD_SCREEN && (d->prim & 0x20) ? VS_FLAT : VS_PLACED) : d->bones | colour << 2 | (d->kind == ZD_ENV_POS ? 1u : d->kind == ZD_ENV_NORMAL ? 2u : d->kind == ZD_BEND ? 3u : 0) << 4;
    Vs *v = vertex_program(vkey);
    if (!v) { S.no_program++; return; }
    const Pal *pal = NULL;
    int amin = 0, amax = 128;
    Pass p;
    memset(&p, 0, sizeof p);
    if (d->prim & 0x10) {
        uvs[0] = f->uvs[0]; uvs[1] = f->uvs[1];
        pal = f->pal;
        if (pal) { amin = pal->amin; amax = pal->amax; }
        p.fk = 1 | (unsigned)(d->tex0 >> 34 & 1) << 1;
    }
    if (d->prim & 0x20) p.fk |= 16;
    p.mask = ((d->frame >> 32 & 0xFFFFFF) == 0xFFFFFF ? 0 : 1) | ((d->frame >> 56) == 0xFF ? 0 : 2);
    if (d->prim & 0x40) {
        unsigned a = d->alpha & 3, b = d->alpha >> 2 & 3, c = d->alpha >> 4 & 3, e = d->alpha >> 6 & 3;
        if (a == 0 && b == 1 && e == 1 && c != 1) p.blend = B_LERP;
        else if (a == 0 && b == 2 && e == 1) p.blend = c == 1 ? B_ADD_DEST : B_ADD;
        else if (a == 2 && b == 0 && e == 1 && c != 1) p.blend = B_SUB;
        else if (a == 0 && b == 2 && e == 2 && c != 1) p.blend = B_SCALE;
        else if (a == b && e == 0) p.blend = B_NONE;
        else { if (odd_blend != (uint32_t)(d->alpha & 255)) LOG("zd_gxm: blending %02x not known\n", (unsigned)(odd_blend = d->alpha & 255)); p.blend = B_LERP; }
        if (c == 2 && p.blend != B_NONE) { uint32_t fix = d->alpha >> 32 & 255; p.fk |= 32; p.test[2] = fix >= 128 ? 1 : (float)fix / 128; }
    }
    /* depth */
    static const int ZF[4] = {SCE_GXM_DEPTH_FUNC_NEVER, SCE_GXM_DEPTH_FUNC_ALWAYS, SCE_GXM_DEPTH_FUNC_LESS_EQUAL, SCE_GXM_DEPTH_FUNC_LESS};
    int zte = d->test >> 16 & 1;
    p.zfunc = zte ? ZF[d->test >> 17 & 3] : SCE_GXM_DEPTH_FUNC_ALWAYS;
    p.zwrite = zte && !(d->zbuf >> 32 & 1);
    /* alpha test: the alphas possible are those of the palette times the vertices' */
    int second = 0, lo, hi;
    zd_alphas(d, verts, &lo, &hi);
    if (zd_unseen(d, hi, !(p.fk & 2) ? 128 : amax)) { S.unseen++; return; }
    if (faint && (p.fk & 34) == 2 && p.blend != B_NONE && (d->alpha & 0x30) == 0 && hi * amax >> 7 < 64) p.fk |= 64;
    if (d->test & 1) {
        int fn = d->test >> 1 & 7, ref = d->test >> 4 & 255, fail = d->test >> 12 & 3, all, none;
        if (p.fk & 2) { lo = lo * amin >> 7; hi = hi * amax >> 7; }
        float r = (float)ref / 128;
        switch (fn) {
        case 0: all = 0; none = 1; break;
        case 2: all = hi < ref; none = lo >= ref; p.test[1] = r - 1 / 256.f; break;
        case 3: all = hi <= ref; none = lo > ref; p.test[1] = r + 1 / 256.f; break;
        case 4: all = lo == ref && hi == ref; none = ref < lo || ref > hi; p.test[0] = r - 1 / 256.f; p.test[1] = r + 1 / 256.f; break;
        case 5: all = lo >= ref; none = hi < ref; p.test[0] = r - 1 / 256.f; break;
        case 6: all = lo > ref; none = hi <= ref; p.test[0] = r + 1 / 256.f; break;
        default: all = 1; none = 0;
        }
        unsigned tk = fn == 2 || fn == 3 ? 2 : fn == 4 ? 3 : 1;
        if (none) { if (fail == 0) return; if (fail == 1 || fail == 3) p.zwrite = 0; if (fail == 2) p.mask = 0; if (fail == 3) p.mask &= 1; }
        else if (!all) {
            if (fail == 1 && p.zwrite) second = (int)tk; /* those that fail are drawn all the same, only without depth */
            else if (fail != 1) p.fk |= tk << 2;
        }
        if (fn == 4 && f->tex == BEFORE) p.test[1] = r + 0.97f / 128;       /* trails, only where the picture's alpha is 0. The GS cuts the product to whole steps, and the blur leaves 1 everywhere: 1 * 64 / 128 has to be 0 */
        if (all || none) p.test[0] = p.test[1] = 0;
    }
    if (bars.wanted && d->kind != ZD_SCREEN) { bars_clip(1); bars_near(d); }
    if (vkey == VS_PLACED) {
        AT(ZD_AT_CORNERS);
        const ZdVertF *c = verts;
        static uint16_t seen[768];
        if (d->nidx > 6 && d->nidx <= 768 && !d->lines && c[0].c[3] + c[d->nverts - 1].c[3] < 256 && zd_unseen(d, 0, 128)) {     /* triangles with alpha 0 at all corners */
            uint32_t n = 0;
            for (uint32_t i = 0; i + 2 < d->nidx; i += 3) if (c[idx[i]].c[3] | c[idx[i + 1]].c[3] | c[idx[i + 2]].c[3]) { seen[n] = idx[i]; seen[n + 1] = idx[i + 1]; seen[n + 2] = idx[i + 2]; n += 3; }
            S.empty += (d->nidx - n) / 3;
            idx = seen; d->nidx = n;
        }
        if (d->nverts > PLACES) { S.skipped++; return; }
        verts = placed(d, verts);
        if (d->lines && f->tex == BEFORE) verts = rows_of(d, verts, &idx);
        if ((outlined = f->out)) {
            const ZdVertF *q = verts;
            ZdVertF side[3];
            if (f->turned) { side[0] = q[0]; side[1] = q[2]; side[2] = q[1]; q = side; }
            verts = cut(outlined, q); d->nidx = outline_n(outlined, &idx); d->nverts = (uint32_t)outlined->use;
        }
        if (d->kind == ZD_FLAT && !(d->prim & 0x10) && (d->prim & 7) == 6 && (p.blend == B_LERP || p.blend == B_NONE) && !(p.fk & 32) && p.mask) bars_look(verts, d->nverts);
    }
    if (second) {                                        /* those that pass write colour and depth, the others only colour */
        Pass o = p;
        p.fk |= (unsigned)second << 2;
        one_pass(d, v, vkey, tex, pal, &p, verts, idx);
        o.zwrite = 0;
        o.fk |= (second == 1 ? 2u : 1u) << 2;
        o.test[1] = p.test[0]; o.test[0] = p.test[1];
        if (second != 3) one_pass(d, v, vkey, tex, pal, &o, verts, idx);
    } else one_pass(d, v, vkey, tex, pal, &p, verts, idx);
}

/* In an explosion a few materials take turns: what find() said of each is kept until the next frame or upload */
static struct Told { uint64_t reg[14]; uint32_t prim, uploads, frame; int least, ok; float like[5]; Found f; } told_of[64];
static struct Told *told(const ZdDraw *d, const float like[5], int least)
{
    const uint32_t *k = (const uint32_t *)(const void *)&d->tex0;
    uint32_t a, b;
    memcpy(&a, &like[0], 4); memcpy(&b, &like[1], 4);
    struct Told *t = &told_of[((k[0] ^ k[1] * 0x85EBCA6Bu) + (a ^ b * 5) * 0xC2B2AE35u + (uint32_t)least) * 0x9E3779B1u >> 26];
    _Static_assert(offsetof(ZdDraw, fba) + 8 - offsetof(ZdDraw, tex0) == sizeof t->reg, "the registers");
    if (t->frame == S.frames && t->uploads == zd_uploads && t->prim == d->prim && t->least == least && !memcmp(t->like, like, sizeof t->like) && !memcmp(t->reg, &d->tex0, sizeof t->reg)) return t;
    t->frame = ~0u; memcpy(t->reg, &d->tex0, sizeof t->reg); t->prim = d->prim; t->least = least; memcpy(t->like, like, sizeof t->like);
    return t;
}
static void later(const ZdDraw *d, const Found *f, const void *verts, const uint16_t *idx);
static int staged = -1;                                  /* 1: lay() is core 2's */
void zd_be_draw(const ZdDraw *din, const void *verts, const uint16_t *idx)
{
    static const uint16_t QI[6] = {0, 1, 2, 2, 1, 3};
    ZdVertF quad[4];
    ZdDraw d;
    Found f;
    if (pass_now < draw_from || !gxvi_in_frame()) return;
    if (staged != 1 && beyond(din, verts)) { zd_at = ZD_AT_LISTS; return; }
    zd_at = ZD_AT_DRAW;
    d = *din;
    if (d.kind == ZD_SCREEN) {
        unsigned type = d.prim & 7;
        if (type == 0) return;
        if (type == 6) {
            const ZdVertF *s = verts;
            for (int i = 0; i < 4; i++) {
                quad[i] = s[1];
                if (!(i & 1)) { quad[i].p[0] = s[0].p[0]; quad[i].uv[0] = s[0].uv[0]; }
                if (!(i & 2)) { quad[i].p[1] = s[0].p[1]; quad[i].uv[1] = s[0].uv[1]; }
            }
            verts = quad; idx = QI; d.nverts = 4; d.nidx = 6;
        } else d.lines = type < 3;
    }
    if (d.stays) {                                       /* in this frame the same place is the same corners */
        float like[5] = {0};
        memcpy(like, &verts, sizeof verts);
        struct Told *t = told(&d, like, 100);
        if (t->frame != S.frames) { t->ok = find(&d, verts, &t->f); t->uploads = zd_uploads; t->frame = S.frames; }
        if (!t->ok) return;
        f = t->f;
    } else if (!find(&d, verts, &f)) return;
    if (staged == 1) later(&d, &f, verts, idx);
    else lay(&d, &f, verts, idx);
}

/* A run of sprites: the first with a new alpha or another part of the texture is drawn as any other, and settles what those after it with the
 * same need; they are only put behind it. The same sums as placed()'s. */
static void lay_sprites(const ZdDraw *d, const Found *f, const ZdSprite *s, uint32_t n, int on)      /* f: of all of them; NULL: to be looked up here */
{
    static const uint16_t QI[6] = {0, 1, 2, 2, 1, 3};
    const float (*k)[4] = (const float (*)[4])d->k->m;
    float ox = (float)((d->xyoffset & 0xFFFF) >> 4), oy = (float)((d->xyoffset >> 32 & 0xFFFF) >> 4), sc[3] = {2 / GW, -2 / GH, 1 / 16777216.f}, of[3] = {-2 * ox / GW - 1, 2 * oy / GH + 1, 0};
    if (d->to_clip) for (int j = 0; j < 3; j++) { of[j] += sc[j] * k[0x3C][j]; sc[j] *= k[0x3B][j]; }
    const float da = d->hdr[2][2], db = da * k[5][2];    /* fire is moved towards the eye, or the wall behind would cut it: placed() has the same */
    const float32x4_t xs = {sc[0], sc[1], 1, 1}, xo = {of[0], of[1], 0, 0}, zs = {1, 1, sc[2], 1}, zo = {0, 0, of[2], 0};
    static float like[5];                                /* texture corners of the sprite that was drawn in full */
    static uint32_t like_c;
    static unsigned came;
    static int liked;
    if (!on) liked = 0;
    for (; n; n--, s++) {
        const float *a = s->v, *b = a + 12;
        uint32_t col;
        uint16x4_t c4 = vmovn_u32(vreinterpretq_u32_s32(vcvtq_s32_f32(vld1q_f32(b + 4))));
        vst1_lane_u32(&col, vreinterpret_u32_u8(vmovn_u16(vcombine_u16(c4, c4))), 0);
        int same = liked && !((col ^ like_c) >> 24) && a[0] == like[0] && a[1] == like[1] && b[0] == like[2] && b[1] == like[3] && b[2] == like[4];
        if (same && came == 0) { S.unseen++; continue; }
        if (!same || came != 1 || !to2.open || D.verts + 16 > 65000 || at_v + 16 * sizeof(ZdVertF) + 64 > end_v || at_i + 96 > end_i) {
            ZdVertF q[4];
            for (int i = 0; i < 4; i++) {
                const float *x = i & 1 ? b : a, *y = i & 2 ? b : a;
                q[i].uv[0] = x[0]; q[i].uv[1] = y[1]; q[i].uv[2] = b[2];
                q[i].p[0] = x[8]; q[i].p[1] = y[9]; q[i].p[2] = b[10];
                memcpy(q[i].c, &col, 4);
            }
            own_m = (const float (*)[4])(const void *)s->m;
            Found own;
            ZdDraw c = *d;
            if (!beyond(d, q)) { appended = 0; if (f || find(d, q, &own)) lay(&c, f ? f : &own, q, QI); }
            own_m = NULL;
            liked = !gone; like[0] = a[0]; like[1] = a[1]; like[2] = b[0]; like[3] = b[1]; like[4] = b[2]; like_c = col; came = appended;
            continue;
        }
        AT(ZD_AT_CORNERS);
        float32x4_t c[4], t[2], r;
        for (int i = 0; i < 4; i++) { float32x4_t x = vld1q_f32(s->m + 4 * i); c[i] = vmlaq_lane_f32(vmulq_f32(x, xs), xo, vget_high_f32(x), 1); }
        t[0] = vmlaq_n_f32(c[3], c[0], a[8]); t[1] = vmlaq_n_f32(c[3], c[0], b[8]);
        float q = b[2], u[2] = {a[0], b[0]}, v[2] = {a[1], b[1]};
        if (q != 1) { q = 1 / q; u[0] *= q; u[1] *= q; v[0] *= q; v[1] *= q; }
        u[0] *= uvs[0]; u[1] *= uvs[0]; v[0] *= uvs[1]; v[1] *= uvs[1];
        ZdVertF o[4];
        for (int i = 0; i < 4; i++) {
            r = vmlaq_n_f32(vmlaq_n_f32(t[i & 1], c[1], i & 2 ? b[9] : a[9]), c[2], b[10]);
            if (d->kind == ZD_FLAT) r = vsetq_lane_f32((vgetq_lane_f32(r, 2) + db) / (vgetq_lane_f32(r, 3) + da) * vgetq_lane_f32(r, 3), r, 2);
            else if (da != 0) r = vsetq_lane_f32(vgetq_lane_f32(r, 2) - db / (vgetq_lane_f32(r, 3) + da), r, 2);
            float32x2_t w = vget_high_f32(r);
            vst1q_f32(o[i].p, vmlaq_lane_f32(vmulq_f32(r, zs), zo, w, 1));       /* its fourth word is written over */
            o[i].uv[0] = u[i & 1]; o[i].uv[1] = v[i >> 1];
            vst1_lane_f32(&o[i].uv[2], w, 1);
            memcpy(o[i].c, &col, 4);
        }
        if (cull) {
            float l = 1.01f, *a0 = o[0].p, *a1 = o[1].p, *a2 = o[2].p, *a3 = o[3].p, w0 = l * o[0].uv[2], w1 = l * o[1].uv[2], w2 = l * o[2].uv[2], w3 = l * o[3].uv[2];
            if ((a0[0] > w0 && a1[0] > w1 && a2[0] > w2 && a3[0] > w3) || (-a0[0] > w0 && -a1[0] > w1 && -a2[0] > w2 && -a3[0] > w3) ||
                (a0[1] > w0 && a1[1] > w1 && a2[1] > w2 && a3[1] > w3) || (-a0[1] > w0 && -a1[1] > w1 && -a2[1] > w2 && -a3[1] > w3)) { S.away++; continue; }
        }
        const uint16_t *from = QI;
        uint32_t nv = outlined ? (uint32_t)outlined->use : 4, ni = outlined ? outline_n(outlined, &from) : 6;
        const ZdVertF *shape = outlined ? cut(outlined, o) : o;
        memcpy(arena + at_v, shape, nv * sizeof *o);
        if (ring_small[to2.own % NCMD].fp) ring_small[to2.own % NCMD].area += covers(shape, from, ni);
        uint16_t *x = (uint16_t *)(void *)(arena + at_i);
        for (uint32_t i = 0; i < ni; i++) x[i] = (uint16_t)(from[i] + D.verts);
        at_v += nv * (uint32_t)sizeof *o; at_i += 2 * ni; D.verts += nv; ring[to2.own % NCMD].n += ni;
        S.merged++;
    }
}

/* ------------------------------------------------------------------ core 2's share
 * Decoding a list, and finding the textures, has to follow the list; all after that can be done later from a copy: is it in the picture, its
 * state, its constants, its corners, telling the GPU. With the fourth core for the sound and the checks ahead core 2 has the time for it. What
 * these functions keep between draws is core 2's while a frame is open and core 1's after carried_out(). */
typedef struct { uint32_t size; uint8_t what, on, other, pad; uint32_t n, gen; uint64_t rows; uint32_t parts, more; } Job;       /* then what it needs, each part from a multiple of 16 on */
_Static_assert(sizeof(Job) == 32, "Job");
enum { JOB_SKIP, JOB_DRAW, JOB_SPRITES, JOB_RUN, JOB_DONE, JOB_GRAB };
#define WORK (128u << 10)                                /* not more: it goes round through the second level cache that all share */
#define UP(x) (((uint32_t)(x) + 15) & ~15u)
static uint8_t work[WORK] __attribute__((aligned(64)));
static struct { uint32_t own, told, n; } wk __attribute__((aligned(64)));              /* core 1's: bytes written and told of, jobs not told of */
static volatile uint32_t work_in __attribute__((aligned(64))), work_out __attribute__((aligned(64)));
static volatile int work_asleep __attribute__((aligned(64))), work_quit;
static SceUID work_sema, work_done, work_thread;
static struct { unsigned us_busy; } wk2 __attribute__((aligned(64)));
static void work_tell(void)
{
    if (wk.told == wk.own) return;
    wk.told = wk.own; wk.n = 0;
    __atomic_store_n(&work_in, wk.own, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&work_asleep, __ATOMIC_SEQ_CST) && __atomic_exchange_n(&work_asleep, 0, __ATOMIC_SEQ_CST)) sceKernelSignalSema(work_sema, 1);
}
static void work_room(uint32_t size)
{
    if (wk.own + size - __atomic_load_n(&work_out, __ATOMIC_ACQUIRE) <= WORK) return;
    work_tell();
    while (wk.own + size - __atomic_load_n(&work_out, __ATOMIC_ACQUIRE) > WORK) sceKernelDelayThread(50);
}
static Job *job_new(int what, uint32_t size)             /* size: with the Job */
{
    size = (size + 31) & ~31u;
    uint32_t at = wk.own % WORK;
    if (at + size > WORK) {
        work_room(WORK - at);
        Job *j = (Job *)(void *)(work + at);
        j->size = WORK - at; j->what = JOB_SKIP;
        wk.own += WORK - at; at = 0;
    }
    work_room(size);
    Job *j = (Job *)(void *)(work + at);
    for (uint32_t i = 0; i < 448; i += 32) __builtin_prefetch(work + (at + size + i) % WORK, 1);       /* where the next one will be written */
    memset(j, 0, sizeof *j);
    j->size = size; j->what = (uint8_t)what;
    return j;
}
static void job_end(const Job *j)
{
    wk.own += j->size;
    if (++wk.n >= 32) work_tell();                       /* not each by itself: waking core 2 costs */
}
static uint8_t *put(uint8_t *to, const void *p, uint32_t n) { memcpy(to, p, n); return to + UP(n); }
static uint32_t rows_size(const ZdDraw *d) { return !d->k ? 0 : d->k != zd_const ? (uint32_t)sizeof(ZdConst) : 16 * (uint32_t)__builtin_popcountll(zd_const_new); }
static uint8_t *put_rows(Job *j, uint8_t *to, const ZdDraw *d)       /* the constants that core 2 does not know yet */
{
    if (!d->k) return to;
    if (d->k != zd_const) { j->other = 1; return put(to, d->k, sizeof(ZdConst)); }
    j->rows = zd_const_new;
    for (uint64_t m = zd_const_new; m; m &= m - 1, to += 16) vst1q_f32((float *)(void *)to, vld1q_f32(d->k->m[__builtin_ctzll(m)]));
    zd_const_new = 0;
    return to;
}
/* Most of what describes a draw is as in the one before: of its 16-byte parts only those that differ go to core 2, which keeps the last one, too */
enum { PARTS = sizeof(ZdDraw) / 16 };
_Static_assert(sizeof(ZdDraw) % 16 == 0 && PARTS <= 16, "ZdDraw");
static union { ZdDraw d; uint32x4_t q[PARTS]; } told_d, know_d;     /* core 1's, core 2's */
static uint32_t parts_new(const ZdDraw *d)               /* a bit for each */
{
    const uint32_t *p = (const uint32_t *)(const void *)d;
    uint16x4_t e[PARTS + 3 & ~3];                        /* 0xFFFF for each word that is the same */
#pragma GCC unroll 16
    for (int i = 0; i < PARTS; i++) e[i] = vmovn_u32(vceqq_u32(vld1q_u32(p + 4 * i), told_d.q[i]));
#pragma GCC unroll 4
    for (int i = PARTS; i < (PARTS + 3 & ~3); i++) e[i] = vdup_n_u16(0xFFFF);
    uint8x8_t half[2] = {vdup_n_u8(0), vdup_n_u8(0)};
    uint16x4_t f[4];
#pragma GCC unroll 4
    for (int i = 0; i < (PARTS + 3) / 4; i++) f[i] = vpmin_u16(vpmin_u16(e[4 * i], e[4 * i + 1]), vpmin_u16(e[4 * i + 2], e[4 * i + 3]));
#pragma GCC unroll 4
    for (int i = (PARTS + 3) / 4; i < 4; i++) f[i] = vdup_n_u16(0xFFFF);
    half[0] = vmovn_u16(vcombine_u16(f[0], f[1])); half[1] = vmovn_u16(vcombine_u16(f[2], f[3]));
    const uint8x8_t bit = vcreate_u8(0x8040201008040201ull);
    uint8x8_t a = vpadd_u8(vand_u8(vmvn_u8(half[0]), bit), vand_u8(vmvn_u8(half[1]), bit));
    a = vpadd_u8(a, a); a = vpadd_u8(a, a);
    return vget_lane_u16(vreinterpret_u16_u8(a), 0) & ((1u << PARTS) - 1);
}
static uint8_t *put_parts(Job *j, uint8_t *to, const ZdDraw *d, uint32_t parts)
{
    j->parts = parts;
    for (uint32_t m = parts; m; m &= m - 1, to += 16) {
        const int i = __builtin_ctz(m);
        const uint32x4_t q = vld1q_u32((const uint32_t *)(const void *)d + 4 * i);
        vst1q_u32((uint32_t *)(void *)to, q); told_d.q[i] = q;
    }
    return to;
}
static const uint8_t *take_parts(const Job *j, const uint8_t *p)
{
    for (uint32_t m = j->parts; m; m &= m - 1, p += 16) know_d.q[__builtin_ctz(m)] = vld1q_u32((const uint32_t *)(const void *)p);
    return p;
}
static void later(const ZdDraw *d, const Found *f, const void *verts, const uint16_t *idx)
{
    zd_at = ZD_AT_COPY;
    uint32_t nv = d->fixed || d->stays ? 0 : d->nverts * (d->is_float ? (uint32_t)sizeof(ZdVertF) : (uint32_t)sizeof(ZdVertI)), ni = d->fixed || d->stays ? 0 : 2 * d->nidx;
    const uint32_t parts = parts_new(d);
    Job *j = job_new(JOB_DRAW, (uint32_t)sizeof *j + 16 * (uint32_t)__builtin_popcount(parts) + UP(sizeof *f) + rows_size(d) + (d->fixed || d->stays ? 16 : UP(nv) + UP(ni)));
    uint8_t *to = put(put_parts(j, (uint8_t *)(j + 1), d, parts), f, sizeof *f);
    to = put_rows(j, to, d);
    if (d->fixed || d->stays) { const void *at[2] = {verts, idx}; memcpy(to, at, sizeof at); }
    else put(put(to, verts, nv), idx, ni);
    job_end(j);
    zd_at = ZD_AT_LISTS;
}
int zd_be_class(int alpha) { return least_of(alpha); }
uint32_t zd_be_frame(void) { return S.frames; }
void zd_be_run(const ZdDraw *d, const float *m, const float *v, uint32_t n)
{
    if (pass_now < draw_from || !gxvi_in_frame()) return;
    const float like[5] = {v[0], v[1], v[12], v[13], v[14]};
    const int least = least_of((int)v[19] & 255);
    struct Told *t = told(d, like, least);
    if (t->frame != S.frames) {
        ZdVertF q[4];
        memset(q, 0, sizeof q);
        for (int i = 0; i < 4; i++) { q[i].uv[0] = like[i & 1 ? 2 : 0]; q[i].uv[1] = like[i & 2 ? 3 : 1]; q[i].uv[2] = like[4]; q[i].c[3] = (uint8_t)(int)v[19]; }
        t->ok = find(d, q, &t->f); t->uploads = zd_uploads; t->frame = S.frames;
    }
    if (!t->ok) return;
    if (staged != 1) {
        ZdSprite s[128];
        for (uint32_t i = 0; i < n; i++) { s[i].m = m + i * ZOE_SPRITE / 4; s[i].v = v + i * 24; }
        lay_sprites(d, &t->f, s, n, 0);
        return;
    }
    zd_at = ZD_AT_COPY;
    const uint32_t parts = parts_new(d);
    Job *j = job_new(JOB_RUN, (uint32_t)sizeof *j + UP(sizeof t->f) + 16 * (uint32_t)__builtin_popcount(parts) + rows_size(d) + 16);
    uint8_t *to = put_rows(j, put_parts(j, put((uint8_t *)(j + 1), &t->f, sizeof t->f), d, parts), d);
    const void *at[2] = {m, v};
    memcpy(to, at, sizeof at);
    j->n = n;
    job_end(j);
    zd_at = ZD_AT_LISTS;
}
void zd_be_sprites(const ZdDraw *d, const ZdSprite *s, uint32_t n, int on)
{
    static Found f;
    static float like[5];                                /* the corners f was looked up for */
    static int known, ok, least, sent;                          /* sent: core 2 has this d */
    if (pass_now < draw_from || !gxvi_in_frame()) return;
    if (staged != 1) { lay_sprites(d, NULL, s, n, on); return; }
    if (!on) known = sent = 0;
    while (n) {
        const float *a = s->v, *b = a + 12;
        int now = least_of((int)b[7] & 255);
        if (!known || now != least || a[0] != like[0] || a[1] != like[1] || b[0] != like[2] || b[1] != like[3] || b[2] != like[4]) {
            ZdVertF q[4];
            memset(q, 0, sizeof q);
            for (int i = 0; i < 4; i++) { q[i].uv[0] = i & 1 ? b[0] : a[0]; q[i].uv[1] = i & 2 ? b[1] : a[1]; q[i].uv[2] = b[2]; q[i].c[3] = (uint8_t)(int)b[7]; }          /* what find() looks at */
            least = now;
            known = 1; like[0] = a[0]; like[1] = a[1]; like[2] = b[0]; like[3] = b[1]; like[4] = b[2];
            struct Told *t = told(d, like, now);
            if (t->frame == S.frames) { ok = t->ok; f = t->f; }
            else { ok = find(d, q, &f); t->ok = ok; t->f = f; t->uploads = zd_uploads; t->frame = S.frames; }
        }
        zd_at = ZD_AT_COPY;
        uint32_t k = 1;
        while (k < n && k < 128 && !memcmp(s[k].v, a, 8) && !memcmp(s[k].v + 12, b, 12) && least_of((int)s[k].v[19] & 255) == least) k++;
        if (ok) {
            const uint32_t parts = sent ? 0 : parts_new(d);
            Job *j = job_new(JOB_SPRITES, (uint32_t)sizeof *j + UP(sizeof f) + (sent ? 0 : 16 * (uint32_t)__builtin_popcount(parts) + rows_size(d)) + 160 * k);
            uint8_t *to = put((uint8_t *)(j + 1), &f, sizeof f);
            j->n = k; j->on = (uint8_t)sent;
            if (!sent) to = put_rows(j, put_parts(j, to, d, parts), d);          /* those that follow have their own matrix, and need no other constant that is new */
            for (uint32_t i = 0; i < k; i++) to = put(put(to, s[i].m, 64), s[i].v, 96);
            job_end(j);
            sent = 1;
        }
        s += k; n -= k;
    }
    zd_at = ZD_AT_LISTS;
}
static const uint8_t *take_rows(const Job *j, const uint8_t *p, ZdDraw *d)
{
    static ZdConst mine, other;                          /* as core 1's at this draw */
    if (!d->k) return p;
    if (j->other) { memcpy(&other, p, sizeof other); d->k = &other; return p + sizeof other; }
    for (uint64_t m = j->rows; m; m &= m - 1, p += 16) vst1q_f32(mine.m[__builtin_ctzll(m)], vld1q_f32((const float *)(const void *)p));
    d->k = &mine;
    return p;
}
static void grab_cmd(void) { Cmd *c = next_cmd(); c->fp = NULL; c->n = CMD_GRAB; close_cmd(); }
static void job_do(Job *j)
{
    if (j->what == JOB_GRAB) { grab_cmd(); return; }
    static ZdDraw sd;                                    /* the sprites' */
    uint8_t *p = (uint8_t *)(j + 1);
    if (j->what == JOB_DRAW) {
        ZdDraw *const d = &know_d.d;
        const Found *f = (const Found *)(const void *)take_parts(j, p);
        const uint8_t *q = take_rows(j, (const uint8_t *)f + UP(sizeof *f), d);
        const void *at[2] = {q, q + UP(d->nverts * (d->is_float ? sizeof(ZdVertF) : sizeof(ZdVertI)))};
        if (d->fixed || d->stays) memcpy(at, q, sizeof at);
        const uint32_t nv = d->nverts, ni = d->nidx;     /* what lay() writes to: core 1 sends only what is new since the last draw, so the rest has to stay as it was told */
        const __typeof__(d->lines) lines = d->lines;
        const __typeof__(d->clamp) clamp = d->clamp;
        static int cut_was;                              /* lay() left out corners */
        if (cut_was && !(j->parts >> offsetof(ZdDraw, nverts) / 16 & 1)) S.cut++;
        if (!beyond(d, at[0])) lay(d, f, at[0], at[1]);
        else if (f->tex && (f->tex == halves.h[0] || f->tex == halves.h[1])) { const ZdVertF *v = at[0]; halves.away |= f->tex == halves.h[1] ? 2 : 1; halves.y[0] = v[0].p[1]; halves.y[1] = v[d->nverts - 1].p[1]; }
        cut_was = d->nverts != nv || d->nidx != ni;
        d->nverts = nv; d->nidx = ni; d->lines = lines; d->clamp = clamp;
    } else if (j->what == JOB_SPRITES) {
        static ZdSprite s[256];
        const Found *f = (const Found *)(const void *)p;
        const uint8_t *q = p + UP(sizeof *f);
        if (!j->on) { q = take_parts(j, q); sd = know_d.d; q = take_rows(j, q, &sd); }
        for (uint32_t i = 0; i < j->n; i++, q += 160) { s[i].m = (const float *)(const void *)q; s[i].v = (const float *)(const void *)(q + 64); }
        lay_sprites(&sd, f, s, j->n, j->on);
    } else if (j->what == JOB_RUN) {
        ZdSprite s[128];
        const Found *f = (const Found *)(const void *)p;
        const uint8_t *q = take_parts(j, p + UP(sizeof *f));
        const float *at[2];
        sd = know_d.d;
        memcpy(at, take_rows(j, q, &sd), sizeof at);
        for (uint32_t i = 0; i < j->n; i++) { s[i].m = at[0] + i * ZOE_SPRITE / 4; s[i].v = at[1] + i * 24; }
        lay_sprites(&sd, f, s, j->n, 0);
    }
}
static int work_loop(SceSize n, void *a)
{
    (void)n; (void)a;
    SceUInt64 t = sceKernelGetProcessTimeWide();
    for (;;) {
        uint32_t in = __atomic_load_n(&work_in, __ATOMIC_ACQUIRE), out = work_out;
        if (in != out) {
            for (; out != in;) {
                Job *j = (Job *)(void *)(work + out % WORK);
                uint32_t size = j->size;
                for (uint32_t i = 0; i < 320; i += 32) __builtin_prefetch(work + (out + size + i) % WORK);       /* the next one */
                int done = j->what == JOB_DONE;
                if (done) finish_cmds();
                else if (j->what != JOB_SKIP) job_do(j);
                out += size;
                __atomic_store_n(&work_out, out, __ATOMIC_RELEASE);
                if (done) sceKernelSignalSema(work_done, 1);
            }
            continue;
        }
        AT(ZD_AT_WAIT);
        wk2.us_busy += (unsigned)(sceKernelGetProcessTimeWide() - t);
        while (__atomic_load_n(&work_in, __ATOMIC_SEQ_CST) == work_out && !work_quit) {
            __atomic_store_n(&work_asleep, 1, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&work_in, __ATOMIC_SEQ_CST) == work_out && !work_quit) sceKernelWaitSema(work_sema, 1, NULL);
        }
        __atomic_store_n(&work_asleep, 0, __ATOMIC_SEQ_CST);
        if (work_quit) return 0;
        t = sceKernelGetProcessTimeWide();
    }
}
void zd_be_grab(uint32_t at, int now)
{
    if (!gxvi_in_frame() || grab.bad) return;
    grab.at = at; grab.frame = S.frames;
    if (!grab_kept || grab.tex <= 0 || !now) return;     /* from the next frame on; the one before is there */
    if (staged != 1) { grab_cmd(); return; }
    job_end(job_new(JOB_GRAB, sizeof(Job)));
}
static void carried_out(void)                            /* until the GPU has been told everything so far */
{
    if (staged != 1) { finish_cmds(); return; }
    job_end(job_new(JOB_DONE, sizeof(Job)));
    work_tell();
    SceUInt64 t = sceKernelGetProcessTimeWide();
    sceKernelWaitSema(work_done, 1, NULL);
    S.us_tail += (unsigned)(sceKernelGetProcessTimeWide() - t);
}

/* ------------------------------------------------------------------ frames */
static struct { unsigned from, to, step; char prefix[96]; } shot;
static void zd_gxm_shots(const char *s)
{
    const char *p = strchr(s, ':');
    if (p && sscanf(s, "%u-%u/%u", &shot.from, &shot.to, &shot.step) == 3) snprintf(shot.prefix, sizeof shot.prefix, "%s", p + 1);
}
static void save_shot(void)
{
    static unsigned next;
    if (!shot.step || frame_pass < shot.from || frame_pass > shot.to || frame_pass < next) return;
    next = frame_pass - (frame_pass - shot.from) % shot.step + shot.step;
    uint8_t *px = malloc(960 * 544 * 4);
    if (!px) return;
    if (gxv_readback(px) >= 0) {
        char name[128];
        snprintf(name, sizeof name, "%s%05u.ppm", shot.prefix, (unsigned)frame_pass);
        for (int i = 0; i < 960 * 544; i++) { px[3 * i] = px[4 * i]; px[3 * i + 1] = px[4 * i + 1]; px[3 * i + 2] = px[4 * i + 2]; }
        FILE *f = fopen(name, "wb");
        if (f) { fprintf(f, "P6 960 544 255\n"); fwrite(px, 3, 960 * 544, f); fclose(f); }
    }
    free(px);
}
/* --draw 2: the frames core 1 worked longest on since the last report, and what they had more of than others */
static SceUInt64 busy_from;                              /* since when core 1 has had work */
static struct Slow { unsigned pass, us, draws, tex, tex_us, pal, batches, blocks, recorded, self, at[ZD_AT_N]; } slowest[4];
static unsigned at2_n[ZD_AT_N];                          /* core 2, if it has a share */
static unsigned at_n[ZD_AT_N];                           /* what core 1 does, seen from core 2 */
static void look_at_frame(void)
{
    static struct Slow was;
    unsigned busy = S.us_busy + (unsigned)(sceKernelGetProcessTimeWide() - busy_from);
    struct Slow n = {pass_now, busy, to2.own, S.tex_new, S.us_tex, S.pal_new, zd_stats.batches, zd_stats.blocks, zd_stats.recorded, zd_stats.self, {0}}, d;
    memcpy(n.at, at_n, sizeof n.at);
    for (unsigned i = 0; i < sizeof n / 4; i++) ((unsigned *)&d)[i] = ((unsigned *)&n)[i] - ((unsigned *)&was)[i];
    d.pass = was.pass; was = n;
    for (int i = 0; i < 4; i++) if (d.us > slowest[i].us) { memmove(slowest + i + 1, slowest + i, sizeof *slowest * (size_t)(3 - i)); slowest[i] = d; break; }
}
/* ------------------------------------------------------------------ the start: the picture of zoe_load.h until the game draws its first texture */
#define LOAD_PASSES 650u                                 /* that many main-loop passes it takes, PAL */
extern volatile int vita_hurry;                          /* hle_vita_bare.c: the game is not held to its clock */
static int loading;
static void load_quad(void *u, const float *p, uint32_t l, uint32_t r)
{
    static const uint8_t at[6] = {0, 1, 2, 0, 2, 3};
    GxvVert v[6];
    (void)u;
    for (int i = 0; i < 6; i++) { int k = at[i]; v[i] = (GxvVert){p[2 * k] * GW / 960, p[2 * k + 1] * 256 / 544, 0, 1, k == 1 || k == 2 ? r : l, 0, 0, 1}; }
    gxv_draw(GXV_TRIANGLES, v, 6, &(GxvState){.color_write = 1});
}
static void load_picture(void)
{
    static unsigned n;
    float now = (float)sceKernelGetProcessTimeWide() / 1e6f;
    n++;
    if (S.tex_new || hle_mainloop_iters > 2 * LOAD_PASSES) {
        loading = vita_hurry = 0;
        LOG("zd_gxm: the game's first picture at pass %llu, %.1f s after the start; %u loading pictures\n", (unsigned long long)hle_mainloop_iters, now, n - 1);
        return;
    }
    gxvi_forget();
    zoe_load_picture(load_quad, NULL, .04f + .96f * (float)hle_mainloop_iters / LOAD_PASSES, now);
}
static void begin(void)
{
    if (with_sampler) look_at_frame();
    if (small.look) small.last = small.most;
    small.kept = small.from > 0 && small.last >= .9f * small.from;        /* storing the depth slows all cores, by a millisecond and more: only when the last frame came near */
    small.look = small.from > 0 && (small.last >= .5f * small.from || S.frames % 4 == 0);     /* another one, on core 2: far below, every fourth will do */
    if (small.most > small.peak) small.peak = small.most;
    small.most = 0; small.used = 0; clip_now.on = 0; window_now = NO_WINDOW;
    const int asked = (grab.at != ~0u && S.frames - grab.frame < 4) || S.frames - virus < 4;
    if (asked && !grab.tex) { grab.tex = gxv_rt_create(SW, SH, 0); if (grab.tex <= 0) { LOG("zd_gxm: no copy of the picture: %d\n", grab.tex); grab.bad = 1; } }
    grab_kept = small.kept || asked;
    gxv_rt_keep_depth(grab_kept);
    if (gxv_frame_begin() < 0) return;
    S.frames++;
    sceGxmSetViewport(gxvi_ctx(), 480, 480, 272, -272, 1, -1);
    window_is(NULL);
    uint32_t slot = gxv_epoch() % 3;
    at_v = slot * (ARENA + ARENA_I); end_v = at_v + ARENA; at_i = end_v; end_i = at_i + ARENA_I;
    D.open = 0; UK.gen = 0; UK.vkey = ~0u;
    outlines_new = 0;
    if (noutline > 48) { noutline = 0; memset(outline_of, 0, sizeof outline_of); }
    bars.was_top = bars.top; bars.was_bottom = bars.bottom; bars.top = 0; bars.bottom = 544;
    if (bars.on) bars_clip(0);
    bars.wanted = bars.was_top >= 32 || bars.was_bottom <= 512;
    if (S.frames % 60 == 0 || ntx > NTEX / 2 || tex_bytes() > TEX_LIMIT) tex_trim();
}
void zd_be_flip(void)
{
    static SceUInt64 shown;
    zd_at = ZD_AT_FRAME;
    if (loading && !S.tex_new) {                         /* the game is much faster than the screen now: not every one is shown */
        SceUInt64 now = sceKernelGetProcessTimeWide();
        if (now - shown < 16000) { zd_at = ZD_AT_LISTS; return; }
        shown = now;
    }
    if (gxvi_in_frame()) { carried_out(); halves_look(); if (loading) load_picture(); gxv_frame_end(); save_shot(); }
    frame_pass = pass_now;
    begin();
    zd_at = ZD_AT_LISTS;
}

/* ------------------------------------------------------------------ the thread and its queue */
#define NQ 4096
static struct { int ch; uint32_t chcr, madr, qwc, tadr, pass; } q[NQ];
static volatile uint32_t q_in, q_out;
static SceUID q_sema, q_thread;
static volatile int quit, asleep;
static SceUID ck_sema, ck_thread;
static int ck_on = 1;                                     /* --ahead 2: without the game's thread */
void zd_be_yield(void) { sceKernelDelayThread(50); }
void zd_be_check(void) { if (ck_thread > 0) sceKernelSignalSema(ck_sema, 1); else zd_check_none(); }
static int find_kb = 512;                                /* --find: so much of the game's memory in a frame */
static unsigned us_prepared;
static int check_thread(SceSize n, void *a)             /* core 2, or the fourth: models and textures looked at ahead of the drawing */
{
    (void)n; (void)a;
    for (;;) {
        sceKernelWaitSema(ck_sema, 1, NULL);
        if (quit) { zd_check_none(); return 0; }
        zd_check_ahead();
        zd_find_lists((uint32_t)find_kb << 10);          /* in the frame's memory lists are found that core 1 may write down when it has nothing else to do */
    }
}
static int only_gpu;                                     /* --draw 3: the GPU's time by itself */

static void barrier(void) { __asm__ volatile("dmb ish" : : : "memory"); }
static int draw_thread(SceSize n, void *a)
{
    (void)n; (void)a;
    char err[200] = "";
    GxvConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.vp_gxp = gxv_shader_one(GXV_SHADER_SRC[0].name, 1, GXV_SHADER_SRC[0].text, GXV_SHADER_SRC[0].len, SHADERS, err, sizeof err);
    cfg.fp_gxp = gxv_shader_one(GXV_SHADER_SRC[1].name, 0, GXV_SHADER_SRC[1].text, GXV_SHADER_SRC[1].len, SHADERS, err, sizeof err);
    cfg.guest_w = (unsigned)GW; cfg.guest_h = 256;
    cfg.vertex_arena_bytes = 64 << 10;                   /* gxv's own, not used here */
    cfg.clear_depth = 1;
    cfg.vertex_ring = 4u << 20;
    cfg.debug = GXV_DBG_NO_VSYNC | (only_gpu ? GXV_DBG_FINISH : 0);
    int r = cfg.vp_gxp && cfg.fp_gxp ? gxv_init(&cfg) : -1;
    if (r >= 0) {
        gxv_shown_tex();                                 /* its handles, before core 1 and core 2 both ask for some */
        SceUID u = sceKernelAllocMemBlock("zd_arena", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 3 * (ARENA + ARENA_I) + sizeof(uint32_t[NPAL][256]) + 4096, NULL);
        void *b = NULL;
        if (u >= 0) sceKernelGetMemBlockBase(u, &b);
        r = b ? sceGxmMapMemory(b, 3 * (ARENA + ARENA_I) + sizeof(uint32_t[NPAL][256]) + 4096, SCE_GXM_MEMORY_ATTRIB_READ) : u;
        arena = b;
        pal_mem = (void *)(arena + 3 * (ARENA + ARENA_I));
        small.quad = (void *)(pal_mem + NPAL);
        u = sceKernelAllocMemBlock("zd_kept", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, KEPT, NULL);
        if (u >= 0 && sceKernelGetMemBlockBase(u, &b) >= 0 && sceGxmMapMemory(b, KEPT, SCE_GXM_MEMORY_ATTRIB_READ) >= 0) kept = b;
        else LOG("zd_gxm: no memory for models: %08x\n", (unsigned)u);
    }
    if (r < 0) {
        LOG("zd_gxm: no picture: %08x %s\n", (unsigned)r, err);
        hle_plat_log_flush();
        if (!cfg.vp_gxp || !cfg.fp_gxp) zoe_cannot_start("FILE MISSING: UR0:DATA/LIBSHACCCG.SUPRX", "THE FIRST START NEEDS IT TO MAKE THE SHADERS");
        alive = -1;
        return 0;
    }
    small_init();
    if (staged < 0) staged = vita_spare_core() != SCE_KERNEL_CPU_MASK_USER_2;
    if (staged) {
        work_sema = sceKernelCreateSema("zoe_work", 0, 0, 1 << 20, NULL); work_done = sceKernelCreateSema("zoe_work_done", 0, 0, 1, NULL);
        work_thread = sceKernelCreateThread("zoe_lay", work_loop, 0x10000100, 1 << 20, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
        at_is = &stage_at; split = 0;
        if (work_sema < 0 || work_done < 0 || work_thread < 0 || sceKernelStartThread(work_thread, 0, NULL) < 0) { LOG("zd_gxm: no thread for core 2 %08x\n", (unsigned)work_thread); staged = 0; at_is = &zd_at; }
    }
    if (split) {
        ring_sema = sceKernelCreateSema("zoe_ring", 0, 0, 1 << 20, NULL); ring_done = sceKernelCreateSema("zoe_ring_done", 0, 0, 1, NULL);
        ring_thread = sceKernelCreateThread("zoe_tell", ring_loop, 0x10000100, 0x8000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
        if (ring_sema < 0 || ring_done < 0 || ring_thread < 0 || sceKernelStartThread(ring_thread, 0, NULL) < 0) { LOG("zd_gxm: no second thread %08x\n", (unsigned)ring_thread); split = 0; }
    }
    LOG("zd_gxm: ready after %.2f s\n", (double)sceKernelGetProcessTimeWide() / 1e6);
    alive = 1;
    SceUInt64 t1 = busy_from = sceKernelGetProcessTimeWide();
    begin();
    while (loading && q_out == q_in && !quit) { load_picture(); gxv_frame_end(); begin(); sceKernelDelayThread(16000); }     /* the program itself is being loaded */
    t1 = busy_from = sceKernelGetProcessTimeWide();
    for (;;) {
        if (q_out == q_in) {                             /* the game sends 200 lists a frame, all at once: no waking up for each */
            if (staged == 1) work_tell();
            SceUInt64 t0 = sceKernelGetProcessTimeWide();
            S.us_busy += (unsigned)(t0 - t1);
            zd_at = ZD_AT_WAIT;
            while (q_out == q_in && !quit) {
                __atomic_store_n(&asleep, 1, __ATOMIC_SEQ_CST);
                if (q_out != q_in || quit) break;
                SceUInt soon = 500;
                if (!zd_prepare_waits()) { sceKernelWaitSema(q_sema, 1, NULL); continue; }
                if (sceKernelWaitSema(q_sema, 1, &soon) >= 0 || q_out != q_in) continue;       /* the next list of this frame */
                SceUInt64 from = sceKernelGetProcessTimeWide();
                while (q_out == q_in && !quit && zd_prepare()) { }
                us_prepared += (unsigned)(sceKernelGetProcessTimeWide() - from);
            }
            __atomic_store_n(&asleep, 0, __ATOMIC_SEQ_CST);
            zd_at = ZD_AT_LISTS;
            t1 = busy_from = sceKernelGetProcessTimeWide();
            S.us_wait += (unsigned)(t1 - t0);
        }
        if (quit) break;
        barrier();
        uint32_t i = q_out % NQ;
        pass_now = q[i].pass;
        zd_kick(q[i].ch, q[i].chcr, q[i].madr, q[i].qwc, q[i].tadr);
        barrier();
        q_out++;
    }
    if (gxvi_in_frame()) { carried_out(); gxv_frame_end(); }
    if (staged == 1) { work_quit = 1; sceKernelSignalSema(work_sema, 1); sceKernelWaitThreadEnd(work_thread, NULL, NULL); }
    if (split) { ring_quit = 1; sceKernelSignalSema(ring_sema, 1); sceKernelWaitThreadEnd(ring_thread, NULL, NULL); }
    sceGxmDisplayQueueFinish();
    sceGxmFinish(gxvi_ctx());
    sceGxmUnmapMemory(arena);
    if (kept) sceGxmUnmapMemory(kept);
    gxv_shutdown();
    return 0;
}
void bare_gfx_stop(void)
{
    while (q_thread > 0 && !alive) sceKernelDelayThread(1000);       /* still starting */
    if (alive <= 0) return;
    alive = -1;
    quit = 1;
    sceKernelSignalSema(q_sema, 1);
    SceUInt timeout = 2000000;
    if (ck_thread > 0) { sceKernelSignalSema(ck_sema, 1); sceKernelWaitThreadEnd(ck_thread, NULL, &timeout); }
    sceKernelWaitThreadEnd(q_thread, NULL, &timeout);
}

static unsigned us_held;                                 /* core 0 waiting for core 1 */
static uint32_t held_to;
static int held(void) { return (int32_t)(held_to - q_out) > 0 && alive > 0; }
static void done_to(uint32_t n)                          /* until core 1 has done the first n lists */
{
    if ((int32_t)(n - q_out) <= 0) return;
    HLE_FID_SCOPE(4);
    uint64_t t = sceKernelGetProcessTimeWide();
    held_to = n;
    while (held()) { if (ck_on == 1) zd_check_help(held); if (held()) sceKernelDelayThread(50); }
    us_held += (unsigned)(sceKernelGetProcessTimeWide() - t);
}
static void drain(void) { done_to(q_in); }
void zd_be_drain(void) { if (alive > 0) drain(); }
static void enqueue(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr)
{
    static uint32_t half;                                /* the game builds one frame's lists in 1e00000.., the next in 1f00000.. */
    uint32_t at = (chcr >> 2 & 3 ? tadr : madr) >> 20 & 31;
    int frame = at == 0x1E || at == 0x1F;
    if (alive < 0) return;
    int first = frame && at != half;                     /* a new frame: the other half is about to be written again */
    if (first) { half = at; if (q_in != q_out) S.late++; }
    while (q_in - q_out >= NQ) sceKernelDelayThread(100);
    uint32_t i = q_in % NQ;
    q[i].ch = ch; q[i].chcr = chcr; q[i].madr = madr; q[i].qwc = qwc; q[i].tadr = tadr; q[i].pass = (uint32_t)hle_mainloop_iters;
    barrier();
    __atomic_store_n(&q_in, q_in + 1, __ATOMIC_SEQ_CST);
    if (__atomic_exchange_n(&asleep, 0, __ATOMIC_SEQ_CST)) sceKernelSignalSema(q_sema, 1);
    if (first) done_to(q_in - 1);                        /* the frame before; core 1 goes on with this one meanwhile */
    if (!frame) { S.outside++; drain(); }                /* a buffer the game fills again as soon as it is sent: textures being loaded */
}

static int sampler(SceSize n, void *a)
{
    (void)n; (void)a;
    for (;;) { sceKernelDelayThread(150); at_n[zd_at % ZD_AT_N]++; at2_n[stage_at % ZD_AT_N]++; }
    return 0;
}
static void start(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr);
static void launch(void)
{
    q_sema = sceKernelCreateSema("zd_queue", 0, 0, NQ + 1, NULL);
    SceUID t = q_thread = sceKernelCreateThread("zoe_draw", draw_thread, 0x10000100 - 16, 1 << 20, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
    if (t < 0 || sceKernelStartThread(t, 0, NULL) < 0) { LOG("zd_gxm: no thread %08x\n", (unsigned)t); alive = -1; }
}
void bare_gfx_early(void)                                /* before anything is loaded */
{
    if (hle_gfx_dma != start) return;
    loading = vita_hurry = 1;
    launch();
}
static void start(int ch, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr)     /* the first list */
{
    hle_gfx_dma = NULL;
    while (!alive) sceKernelDelayThread(1000);
    if (alive < 0) return;
    if (ck_on) {
        ck_sema = sceKernelCreateSema("zoe_check", 0, 0, 1000, NULL);
        ck_thread = sceKernelCreateThread("zoe_check", check_thread, 0x10000100 + 8, 0x4000, 0, staged == 1 ? vita_spare_core() : SCE_KERNEL_CPU_MASK_USER_2, NULL);
        if (ck_thread > 0) sceKernelStartThread(ck_thread, 0, NULL);
    }
    if (with_sampler) {
        SceUID s = sceKernelCreateThread("zoe_draw_at", sampler, 0x10000100 - 32, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
        if (s >= 0) sceKernelStartThread(s, 0, NULL);
    }
    hle_gfx_dma = enqueue;
    enqueue(ch, chcr, madr, qwc, tadr);
}
static uint64_t us_now(void) { return sceKernelGetProcessTimeWide(); }
static const char *const AT_NAME[ZD_AT_N] = {"lists", "uploads", "batches", "draws", "textures", "palettes", "state", "uniforms", "copy", "gpu", "frame", "wait", "convert", "indices", "tags", "unpack", "start", "gif", "again", "corners", "hash", "find", "replay", "away"};
static void report(void)
{
    static unsigned f0, d0, m0, b0, w0, n0, l0;
    static uint32_t zb, zv;
    GxvStats g;
    gxv_stats(&g);
    unsigned f = S.frames - f0;
    if (!f) return;
    LOG("DRAW frames %u: draws %u merged %u, core 1 busy %.2f ms, waits %.2f ms per frame; textures new %u live %u (%u KB, refused %u), palettes new %u, late %u, sent at once %u, skipped %u, from the picture before %u, no program %u, gxv %d\n", f, (tl2.draws - d0) / f,
        (S.merged + tl2.merged - m0) / f, (float)(S.us_busy - b0) / 1000.f / (float)f, (float)(S.us_wait - w0) / 1000.f / (float)f, S.tex_new - n0, (unsigned)ntx, g.tex_bytes >> 10, S.no_memory, S.pal_new, S.late - l0, S.outside, S.skipped, S.behind, S.no_program, g.last_error);
    static GxvStats o;
    static unsigned t0;
#define PER(x) ((float)(g.x - o.x) / 1000.f / (float)f)
    LOG("DRAW   of core 1, ms per frame: new textures %.2f, gxv: begin %.2f fence %.2f end %.2f queue %.2f\n", (float)(S.us_tex - t0) / 1000.f / (float)f, PER(us_begin), PER(us_wait), PER(us_end), PER(us_dq));
    static uint32_t zm, zg, za, zs, zr, zt;
    LOG("DRAW   contents checked per frame: on core 2 %u, on core 1 %u; models not looked at %u\n", (zd_stats.ahead - za) / f, (zd_stats.self - zs) / f, (zd_stats.trusted - zt) / f);
    zt = zd_stats.trusted; za = zd_stats.ahead; zs = zd_stats.self;
    uint32_t kept_all = 0;
    for (uint32_t k = 0; k < ZD_SHELVES; k++) kept_all += kept_n[k];
    LOG("DRAW   per frame: batches %u, vertices %u; models %u in %u groups; sprites in runs %u; so far recorded %u (%u with a changing texture), refused %u, moved %u, all forgotten %u times, %u KB\n", (zd_stats.batches - zb) / f, (zd_stats.verts - zv) / f,
        (zd_stats.models - zm) / f, (zd_stats.groups - zg) / f, (zd_stats.sprites - zr) / f, zd_stats.recorded, zd_stats.moving, zd_stats.refused, zd_stats.moved, zd_stats.forgot, kept_all >> 10);
    zm = zd_stats.models; zg = zd_stats.groups; zr = zd_stats.sprites;
    LOG("DRAW   models written down ahead %u, in %u batches and %.0f ms; used %u, not as supposed %u; batches written down when drawn %u\n", zd_stats.prepared, zd_stats.prepared_batches, (double)us_prepared / 1000., zd_stats.used, zd_stats.misfit, zd_stats.new_batches);
    static unsigned h0;
    static unsigned uz;
    static unsigned ez, r0, tl, aw;
    LOG("DRAW   the GPU told by core %d: %.2f ms per frame, core 1 waits for that %.2f ms\n", split || staged == 1 ? 2 : 1, (float)(tl2.us_busy + wk2.us_busy - r0) / 1000.f / (float)f, (float)(S.us_tail - tl) / 1000.f / (float)f);
    r0 = tl2.us_busy + wk2.us_busy; tl = S.us_tail;
    LOG("DRAW   left out: out of view %u per frame, nothing to see %u, and %u triangles; corners wrong but for the copy: %u; bars: %d, %d\n", (S.away - aw) / f, (S.unseen - uz) / f, (S.empty - ez) / f, S.cut, bars.was_top, bars.was_bottom);
    uz = S.unseen; ez = S.empty; aw = S.away;
    LOG("DRAW   core 0 waits for core 1: %.2f ms per frame\n", (float)(us_held - h0) / 1000.f / (float)f);
    h0 = us_held;
    static unsigned sf;
    LOG("DRAW   effects in a small picture: %u times; a run covered the screen %.1f times at most; sheets mended so far: %u\n", small.frames - sf, small.peak, patched);
    sf = small.frames; small.peak = 0;
    if (only_gpu) LOG("DRAW   the GPU alone: %.2f ms per frame (core 1 waits for it)\n", PER(us_gpu));
    zb = zd_stats.batches; zv = zd_stats.verts;
    if (with_sampler) {
        if (tl2.draws - d0 > 1000 * f) zd_bench = us_now;
        static unsigned was[ZD_AT_N];
        char b[640];
        unsigned sum = 0, at = 0;
        float ms = (float)(S.us_busy - b0 + S.us_wait - w0) / 1000.f / (float)f;
        for (int i = 0; i < ZD_AT_N; i++) sum += at_n[i] - was[i];
        for (int i = 0; i < ZD_AT_N && sum; i++) { unsigned n = at_n[i]; at += (unsigned)snprintf(b + at, sizeof b - at, " %s %.2f", AT_NAME[i], (float)(n - was[i]) / (float)sum * ms); was[i] = n; }
        if (sum) LOG("DRAW   sampled, ms per frame:%s\n", b);
        if (staged == 1) {
            static unsigned was2[ZD_AT_N];
            at = 0; b[0] = 0;
            for (int i = 0; i < ZD_AT_N; i++) { unsigned n = at2_n[i] - was2[i]; if (sum && n) at += (unsigned)snprintf(b + at, sizeof b - at, " %s %.2f", AT_NAME[i], (float)n / (float)sum * ms); was2[i] = at2_n[i]; }
            LOG("DRAW   core 2, too:%s\n", b);
        }
        for (int i = 0; i < 4; i++) {
            const struct Slow *w = &slowest[i];
            unsigned t = 0;
            at = 0; b[0] = 0;
            for (int k = 0; k < ZD_AT_N; k++) t += w->at[k];
            for (int k = 0; k < ZD_AT_N && t; k++) if (k != ZD_AT_WAIT && w->at[k] * 100 > t * 6) at += (unsigned)snprintf(b + at, sizeof b - at, " %s %u%%", AT_NAME[k], w->at[k] * 100 / t);
            LOG("DRAW   slow frame, pass %u: %.1f ms; %u draws, %u batches, new: %u textures (%.1f ms), %u palettes, %u models; %u blocks sent, %u own checks;%s\n", w->pass, (float)w->us / 1000.f, w->draws, w->batches, w->tex,
                (float)w->tex_us / 1000.f, w->pal, w->recorded, w->blocks, w->self, b);
        }
        memset(slowest, 0, sizeof slowest);
    }
    o = g; t0 = S.us_tex;
    f0 = S.frames; d0 = tl2.draws; m0 = S.merged + tl2.merged; b0 = S.us_busy; w0 = S.us_wait; n0 = S.tex_new; l0 = S.late;
}

static unsigned each_from, each_to;

/* options: --draw 1; --shots FROM-TO/STEP:PREFIX (main-loop passes; the picture as shown, 960x544) */
int zoe_ref_arg(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) return 0;
    if (!strcmp(argv[*i], "--draw")) { int m = atoi(argv[++*i]); with_sampler = m == 2; only_gpu = m == 3; if (m) hle_gfx_dma = start; return 1; }
    if (!strcmp(argv[*i], "--draw-from")) { draw_from = (uint32_t)atoi(argv[++*i]); return 1; }
    if (!strcmp(argv[*i], "--each")) { sscanf(argv[++*i], "%u-%u", &each_from, &each_to); return 1; }
    if (!strcmp(argv[*i], "--cull")) { cull = atoi(argv[++*i]); return 1; }
    if (!strcmp(argv[*i], "--split")) { split = atoi(argv[++*i]); return 1; }
    if (!strcmp(argv[*i], "--faint")) { faint = atoi(argv[++*i]); return 1; }
    if (!strcmp(argv[*i], "--small")) { small.from = (float)atof(argv[++*i]); return 1; }      /* 0: never */
    if (!strcmp(argv[*i], "--behind")) { behind_on = atoi(argv[++*i]); return 1; }              /* 0: without blur and trails */
    if (!strcmp(argv[*i], "--staged")) { staged = atoi(argv[++*i]); return 1; }
    if (!strcmp(argv[*i], "--ahead")) { ck_on = atoi(argv[++*i]); return 1; }
    if (!strcmp(argv[*i], "--shiny")) { zd_no_shiny = !atoi(argv[++*i]); return 1; }
    if (!strcmp(argv[*i], "--sent")) { zd_no_sent = !atoi(argv[++*i]); return 1; }
    if (!strcmp(argv[*i], "--models")) { zd_no_models = !atoi(argv[++*i]); return 1; }
    if (!strcmp(argv[*i], "--prepare")) { zd_prepare_on = atoi(argv[++*i]); return 1; }      /* 0: models are written down when they are drawn for the first time */
    if (!strcmp(argv[*i], "--find")) { find_kb = atoi(argv[++*i]); return 1; }
    if (!strcmp(argv[*i], "--shots")) { zd_gxm_shots(argv[++*i]); return 1; }
    return 0;
}
/* --each A-B: one line for each of these passes, us: the pass, core 0 held up by core 1, core 1 and core 2 busy, core 1 waiting for the GPU and for core 2;
 * then draws, batches, models drawn, models recorded, contents checked by core 1, new textures and their time, core 0's
 * running time by the system's count, and how often it was taken off by interrupts and by other threads; batches written down, and core 1's time for models prepared. Core 1 is up to a frame behind */
static void each_pass(void)
{
    enum { N = 17 };
    static unsigned was[N], last;
    if (hle_mainloop_iters < each_from || hle_mainloop_iters > each_to) return;
    GxvStats g;
    gxv_stats(&g);
    SceKernelThreadInfo ti = {.size = sizeof ti};
    sceKernelGetThreadInfo(sceKernelGetThreadId(), &ti);
    unsigned now = us_now(), v[N] = {us_held, S.us_busy + (zd_at == ZD_AT_WAIT || zd_preparing ? 0 : now - (unsigned)busy_from), tl2.us_busy + wk2.us_busy, (unsigned)g.us_wait, S.us_tail, tl2.draws, zd_stats.batches, zd_stats.models, zd_stats.recorded, zd_stats.self, S.tex_new, S.us_tex, (unsigned)ti.runClocks, (unsigned)ti.intrPreemptCount, (unsigned)ti.threadPreemptCount, zd_stats.new_batches, us_prepared};
    if (last) {
        char b[200];
        unsigned at = 0;
        for (int i = 0; i < N; i++) at += (unsigned)snprintf(b + at, sizeof b - at, " %u", v[i] - was[i]);
        LOG("EACH %u %u%s\n", (unsigned)hle_mainloop_iters, now - last, b);
    }
    if (with_sampler) {                                  /* and what core 1 did in all of them */
        static unsigned at0[ZD_AT_N], at20[ZD_AT_N];
        if (hle_mainloop_iters == each_from) { memcpy(at0, at_n, sizeof at0); memcpy(at20, at2_n, sizeof at20); }
        if (hle_mainloop_iters == each_to) for (int i = 0; i < ZD_AT_N; i++) LOG("EACHAT %s %u %u\n", AT_NAME[i], at_n[i] - at0[i], at2_n[i] - at20[i]);
    }
    memcpy(was, v, sizeof was);
    last = us_now();
}
void zoe_ref_tick(void)
{
    if (alive > 0 && hle_mainloop_iters % 250 == 0) report();
    if (alive > 0 && each_to) each_pass();
}
