/* w3d_be_vita.c - the 3D world's back-end (hle_w3d.h w3d_be_*) on the Vita GPU through gxv3d (
 * gxv3d.h v1): what the PSP GE does in psp/hle_ge3d.c - transform, lighting, skinning, clipping,
 * fog - now in GXM vertex shaders, from the converted mesh blocks kept in GPU memory.
 *
 * Structure follows the pack's host back-end engine/render/host/hle_w3d_host.c (same authors; PROVENANCE.json), whose
 * CPU model of the GE (load / tri / near clip / window rules) is replaced by gxv3d draws:
 *   - the vertex cache (w3d_plat_arena) is ONE gxv3d mesh: the converter writes the GE blocks straight into GPU memory
 *     (uncached, no flush); a block is drawn by (mesh, byte offset);
 *   - per-frame memory (w3d_be_alloc, copies of the CPU-clipped triangles and of u16 indices) = gxv3d_frame_alloc;
 *   - a cached mesh's sub-list (VTYPE, PRIM..., RET) = one gxv3d_draw per PRIM word, the vertex index advancing
 *     after every PRIM as on the GE (prim 3 list, 4 strip: the GPU alternates the strip winding);
 *   - the epoch (w3d_be_epoch: a block pinned in the current epoch is busy): it advances only when the GPU has
 *     finished every frame that drew in it (gxv_gpu_done_epoch), so a re-bake never overwrites a block in flight;
 *   - camera (projection, fog) once per camera / custom projection; lights and bones per draw (copied by gxv3d).
 * Vertex formats (hle_w3d.h): UV16 = W3dV16 (16 B), UVF = W3dVF (20 B), LIT = any GE vtype (hlay below, the GE layout
 * rule), CPU-clipped W3dVC (24 B, float model space, already in the units the world matrix expects).
 * New file, written for PS2RC-Vita. */
#include <stdlib.h>
#include <alloca.h>
#include "gxq.h"
#include <string.h>
#include "hle.h"
#include "hle_render.h"
#include "hle_w3d.h"
#include "hle_w3d_me.h"
#include "gxv.h"
#include "gxv3d.h"
#ifndef VITA_GXV_DEV_GXP
#include "gxv_shaders.h"                     /* programs compiled on the Vita (hle_raster_vita.c fills it) */
extern GxvShaderSet vita_shaders;
#define GXV3D_GXP_UNLIT_V (vita_shaders.v3d_unlit)
#define GXV3D_GXP_LIT_V (vita_shaders.v3d_lit)
#define GXV3D_GXP_SKIN_V (vita_shaders.v3d_skin)
#define GXV3D_GXP_SKIN4_V (vita_shaders.v3d_skin4)
#endif

int vita_gx_on(void);
void vita_gx_flush(void);
int vita_gx_tex(uint32_t raster);

static W3dCam cam;
static float world[12];
static W3dState cur;
/* host time spent in this back-end's draws and texture lookups (hle_raster_vita.c logs it per window and
   splits the slowest frame) - measured: 2-11 s frames inside render_non_roads that the guest profiler cannot split */
double vita_t_w3d_draw, vita_t_w3d_tex;
/* lever w3d_t3d: hle_host_seconds is
   sceKernelGetProcessTimeWide, a system call; T3D took two per mesh draw (~760 a frame measured, the mesh's own
   "draw" share). Now the clock is read on 1 call in N per timer (env HLE_W3D_T3D=N, default 16; 1 = every call, the
   old behaviour) and the sampled time is scaled by N, as W3D_BB_LEAN does for the hook. Only the profile statistics
   change (vita_t_w3d_draw / vita_t_w3d_tex become estimates); the draws are the same. */
static int t3d_n = -1;
static unsigned t3d_ctr[2];
static int t3d_init(void)
{
    const char *e = getenv("HLE_W3D_T3D");
    t3d_n = e && *e ? atoi(e) : 16;
    if (t3d_n < 1) t3d_n = 1;
    LOG("world3d vita: HLE_W3D_T3D=%d (codegen lever w3d_t3d: the draw / texture timers read the clock on 1 call in "
        "%d, scaled)\n", t3d_n, t3d_n);
    return t3d_n;
}
static inline int t3d_take(int k)
{
    int n = t3d_n > 0 ? t3d_n : t3d_init();
    return n == 1 || (++t3d_ctr[k] % (unsigned)n) == 0;
}
#define T3D(acc, stmt) do { if (t3d_take(&(acc) == &vita_t_w3d_tex)) { double t3d_ = hle_host_seconds(); stmt; \
        acc += (double)t3d_n * (hle_host_seconds() - t3d_); } else { stmt; } } while (0)
static uint32_t tex_raster;
static int tex_filter, tex_au, tex_av, tex_handle, tex_aclass;   /* aclass: hle_raster_alpha_class (0 opaque) */
static uint64_t n_atest_v[4];          /* draw_setup calls by W3dState.atest value (measured: the opaque rule never hit) */
static uint64_t n_at_off, n_at_keep;   /* draws whose alpha test was dropped (opaque) / kept (material alpha < 255) */
static float proj_cur[16];
static int proj_custom;
static W3dLights lights_cur;
static float bones[8][12];
static int nbones_cur;
static int g3d_on;                                 /* gxv3d initialised */
/* (gxv3d v1.7): SKIN4 - hle_w3d_lit.c (Vita copy) converts skinned meshes with the atomic's bone numbers (4 u8
   indices + 4 u8 weights, marked by vtype bit 11) and sends the palette once per atomic (w3d_be_bones64); the render
   thread uploads it (gxv3d_bones) and every following SKIN4 draw uses that handle. HLE_W3D_SKIN4=0: the old 8-bone
   groups. 0 also when gxv3d_init_skin4 fails or the build has no v1.7. */
int w3d_vita_skin4;
static int rt_bone_set;                           /* render thread: the last palette's handle */
static uint64_t n_s4_pal, n_s4_draw;
#ifdef VITA_GXV_V17
typedef struct { int n; float m[][12]; } QBones;
static void x_bones(void *p) { QBones *c = p; rt_bone_set = gxv3d_bones((const float (*)[12])c->m, (unsigned)c->n); }
/* (measured: a ped stretched / gone for a frame, a stretched model flashing past the camera; "the ped blinks" since an
   35): gxv3d_frame_alloc, the frame ring of GPU memory, is not thread-safe, but x_bones (render thread, gxv3d_bones)
   took the palette from it while the main core took index blocks and vertex copies (ring_alloc) - now and then both got
   the same bytes. The palette is now allocated and filled on the main core (ring_alloc; gxv3d_bones' layout, the full
   64-bone block it allocates when SKIN4's program reads the default buffer) and the render thread only takes the handle.
   HLE_W3D_BONES_MAIN=0: the old path (render thread allocates). */
typedef struct { int h; } QBoneSet;
static void x_boneset(void *p) { rt_bone_set = ((QBoneSet *)p)->h; }
static int bones_main = -1;
static void *ring_alloc(unsigned bytes, int *mesh, unsigned *off);
#endif
void w3d_be_bones64(int n, const float (*m)[12])
{
#ifdef VITA_GXV_V17
    if (n < 1 || n > 64 || g3d_on <= 0) return;
    n_s4_pal++;
    if (bones_main < 0) {
        const char *e = getenv("HLE_W3D_BONES_MAIN");
        bones_main = e && *e ? atoi(e) != 0 : 1;
        LOG("world3d vita: HLE_W3D_BONES_MAIN=%d (073: SKIN4 palettes allocated on the main core)\n", bones_main);
    }
    if (bones_main && gxq_on()) {
        int rm;
        unsigned off;
        float *o = ring_alloc(64u * 48u, &rm, &off);          /* GXV3D_MAX_PALETTE bones, as gxv3d_bones */
        if (!o) return;
        memset(o + 12u * (unsigned)n, 0, (size_t)(64 - n) * 48u);
        for (int b = 0; b < n; b++)
            for (int c = 0; c < 3; c++) {
                const float *B = m[b];
                float *q = &o[4 * (3 * b + c)];
                q[0] = B[c]; q[1] = B[3 + c]; q[2] = B[6 + c]; q[3] = B[9 + c];
            }
        QBoneSet *s = gxq_alloc(x_boneset, sizeof *s);
        s->h = (int)(off / 16u) + 1;
        gxq_commit();
        return;
    }
    if (gxq_on()) {
        QBones *c = gxq_alloc(x_bones, (uint32_t)(sizeof *c + (size_t)n * 48u));
        c->n = n;
        memcpy(c->m, m, (size_t)n * 48u);
        gxq_commit();
    } else rt_bone_set = gxv3d_bones(m, (unsigned)n);
#else
    (void)n; (void)m;
#endif
}
static inline void s4_fix(Gxv3dDraw *d)           /* render thread (or the caller without the queue) */
{
#ifdef VITA_GXV_V17
    if (d->variant == GXV3D_SKIN4) d->bone_set = rt_bone_set;
#else
    (void)d;
#endif
}
static uint64_t n_atomics, n_meshes, n_ranges, n_draws, n_idx, n_cpu, n_skip_tex, n_nolocate, n_ep_adv;
/* the gxv3d frame ring: bytes this frame (all frame_alloc calls go through ring_alloc), the peak per profile
   window, and failed allocations (a NULL = that draw is skipped) */
static uint32_t ring_frame_tag, ring_bytes, ring_peak;
static uint64_t n_ring_fail;
static void *ring_alloc(unsigned bytes, int *mesh, unsigned *off)
{
    uint32_t f = gxv_epoch();
    if (f != ring_frame_tag) { ring_frame_tag = f; ring_bytes = 0; }
    /* no gxq_lock: only the game thread allocates from the frame ring and the render thread never touches
       the allocator; the frame switch happens after gxq_sync. The lock here serialised the game thread behind every
       GXM call of the render thread (measured: render_scene +11 ms). */
    void *p = gxv3d_frame_alloc(bytes, mesh, off);
    if (!p) { n_ring_fail++; return NULL; }
    ring_bytes += bytes;
    if (ring_bytes > ring_peak) ring_peak = ring_bytes;
    return p;
}

/* ------------------------------------------------------------------ memory: host pointer -> (mesh, byte offset) */
#define MAX_REG 64
static struct { const uint8_t *p; uint32_t n; int mesh; unsigned off; uint32_t frame; } reg[MAX_REG];
static int nreg;
static int arena_mesh;
static uint8_t *arena_cpu, *arena_gpu;              /* cached copy of the vertex cache + its GPU mirror */
static uint32_t arena_n;
static uint64_t n_mirror_bytes;
int vita_w3d_mirror = 1, vita_w3d_audit = 0;        /* hle_vita.c --w3d-mirror 0|1, --arena-audit 0|1 */
static uint32_t cur_frame_tag;                     /* frame allocations are valid for this gxv frame only */
static void reg_add(const void *p, uint32_t n, int mesh, unsigned off, uint32_t frame)
{
    for (int i = 0; i < nreg; i++)                   /* drop stale frame entries first */
        if (reg[i].frame && reg[i].frame != cur_frame_tag) reg[i--] = reg[--nreg];
    if (nreg == MAX_REG) {                           /* full: oldest frame entry goes */
        for (int i = 0; i < nreg; i++) if (reg[i].frame) { reg[i] = reg[--nreg]; break; }
        if (nreg == MAX_REG) return;
    }
    reg[nreg].p = p; reg[nreg].n = n; reg[nreg].mesh = mesh; reg[nreg].off = off; reg[nreg].frame = frame;
    nreg++;
}
static int locate(const void *p, uint32_t bytes, int *mesh, unsigned *off)
{
    const uint8_t *q = (const uint8_t *)p;
    for (int i = 0; i < nreg; i++)
        if (q >= reg[i].p && q + bytes <= reg[i].p + reg[i].n && (!reg[i].frame || reg[i].frame == cur_frame_tag)) {
            *mesh = reg[i].mesh;
            *off = reg[i].off + (unsigned)(q - reg[i].p);
            return 1;
        }
    return 0;
}
/* a host block the GPU cannot see (or a past frame's): copy it into this frame's memory */
static int to_gpu(const void *p, uint32_t bytes, int *mesh, unsigned *off)
{
    if (locate(p, bytes, mesh, off)) return 1;
    void *d = ring_alloc((bytes + 15u) & ~15u, mesh, off);
    if (!d) return 0;
    memcpy(d, p, bytes);
    return 1;
}

void *w3d_plat_arena(uint32_t bytes)
{
    if (!vita_gx_on() || g3d_on <= 0) {
        if (!g3d_on && vita_gx_on()) {
            extern int vita_g3d_ring_mb;
            gxq_lock();
            int rc = gxv3d_init(GXV3D_GXP_UNLIT_V, GXV3D_GXP_LIT_V, GXV3D_GXP_SKIN_V, (unsigned)vita_g3d_ring_mb << 20);
            gxq_unlock();
            g3d_on = rc >= 0 ? 1 : -1;
            LOG("world3d vita: gxv3d_init %d\n", rc);
#ifdef VITA_GXV_V17
            if (g3d_on > 0) {
                const char *e = getenv("HLE_W3D_SKIN4");
                int want = e && *e ? atoi(e) != 0 : 1, r4 = 0;
                if (want) { gxq_lock(); r4 = gxv3d_init_skin4(GXV3D_GXP_SKIN4_V); gxq_unlock(); }
                w3d_vita_skin4 = want && r4 >= 0;
                LOG("world3d vita: SKIN4 (gxv3d v1.7) HLE_W3D_SKIN4=%d init %d -> %s\n", want, r4,
                    w3d_vita_skin4 ? "on (64-bone palette per atomic)" : "off (8-bone groups)");
            }
#endif
        }
        if (g3d_on <= 0) return calloc(1, bytes);
    }
    gxq_lock();
    int m = gxv3d_mesh_create(bytes);
    gxq_unlock();
    void *p = m > 0 ? gxv3d_mesh_map(m) : NULL;
    if (!p) { LOG("world3d vita: GPU arena of %u bytes FAILED (%d)\n", bytes, m); return calloc(1, bytes); }
    memset(p, 0, bytes);
    if (!arena_mesh) arena_mesh = m;
    /* the converter and every per-frame reader (mesh lookup, PRIM words) used to work in the UNCACHED GPU
       block - one bus transaction per access. Now the pack gets a CACHED copy and this back-end mirrors each range
       the pack flushes (w3d_plat_flush, its PSP dcache-writeback point) into the GPU block at the same offset; the
       GPU draws from the mirror (locate maps the cached range to the mesh). The user API has no dcache writeback
       for GPU-mapped cached memory (device layer), so the mirror is plain uncached memory written sequentially. */
    uint8_t *cpu = NULL;
    if (vita_w3d_mirror && !posix_memalign((void **)&cpu, 64, bytes) && cpu) {
        memset(cpu, 0, bytes);
        arena_cpu = cpu; arena_gpu = p; arena_n = bytes;
        reg_add(cpu, bytes, m, 0, 0);
        LOG("world3d vita: vertex cache arena %u KB: cached copy + GPU mirror (mesh %d)\n", bytes >> 10, m);
        return cpu;
    }
    reg_add(p, bytes, m, 0, 0);
    LOG("world3d vita: vertex cache arena %u KB in GPU memory (mesh %d)\n", bytes >> 10, m);
    return p;
}
void w3d_plat_flush(const void *p, uint32_t bytes)
{
    const uint8_t *q = (const uint8_t *)p;
    if (!arena_cpu || q < arena_cpu || q >= arena_cpu + arena_n) return;   /* not the arena (or no mirror): nothing */
    uint32_t off = (uint32_t)(q - arena_cpu);
    if (bytes > arena_n - off) bytes = arena_n - off;
    memcpy(arena_gpu + off, q, bytes);
    n_mirror_bytes += bytes;
}
/* --arena-audit: once per profile window, how many arena bytes differ between the cached copy and the GPU mirror
   (a write the pack did not flush would show here; expected 0) */
static uint64_t arena_audit(void)
{
    if (!arena_cpu || !vita_w3d_audit) return 0;
    uint64_t d = 0;
    for (uint32_t i = 0; i < arena_n; i += 4096u) {
        uint32_t k = arena_n - i < 4096u ? arena_n - i : 4096u;
        if (memcmp(arena_cpu + i, arena_gpu + i, k))
            for (uint32_t j = 0; j < k; j++) d += arena_cpu[i + j] != arena_gpu[i + j];
    }
    return d;
}
uint32_t w3d_plat_us(void) { return (uint32_t)(hle_host_seconds() * 1e6); }

/* ------------------------------------------------------------------ epoch */
static uint32_t ep = 1, ep_last_frame;
/* frame epochs (HLE_W3D_FEPOCH, default 1): the epoch is the gxv frame being recorded (gxv_epoch) and an entry
   pinned in frame E is busy until gxv_gpu_done_epoch() > E (the Vita hle_w3d.c calls w3d_be_pin_busy).
   The old single epoch advanced only when the GPU had finished the frame being recorded - about once in 7 frames -
   so every mesh drawn since counted busy: no in-place re-bake ever (measured, w3d_me=0: stale colours, black flicker). */
static int fep = -1;
static int fep_on(void)
{
    if (fep < 0) {
        const char *e = getenv("HLE_W3D_FEPOCH");
        fep = e && *e ? atoi(e) != 0 : 1;
        LOG("world3d vita: HLE_W3D_FEPOCH=%d (%s)\n", fep, fep ? "frame epochs: busy until the GPU finished that frame" :
            "the single epoch");
    }
    return fep;
}
uint32_t w3d_be_epoch(void)
{
    if (g3d_on > 0 && fep_on()) return gxv_epoch() + 1u;   /* (+1: never 0, an unused entry's pin) */
    if (g3d_on > 0 && gxv_gpu_done_epoch() > ep_last_frame) {   /* every frame that drew in ep is finished */
        ep++;
        n_ep_adv++;
        ep_last_frame = gxv_epoch();
    }
    return ep;
}
int w3d_be_pin_busy(uint32_t pin)
{
    if (g3d_on > 0 && fep_on()) return pin && gxv_gpu_done_epoch() + 1u <= pin;   /* frame pin-1 not done yet */
    return pin == w3d_be_epoch();
}
static void bat_submit(void);
void w3d_be_kick(void) { bat_submit(); }   /* 064: the end of a flush - the render thread starts on the batch */

/* ------------------------------------------------------------------ layouts */
typedef struct { int nw, wsz, uvf, nf, pf; uint32_t woff, uvoff, noff, poff, size; } HLay;
static HLay hlay(uint32_t vt)                       /* the GE layout rule (as hle_w3d_host.c) */
{
    static const int esz[4] = {0, 1, 2, 4};
    HLay l;
    memset(&l, 0, sizeof l);
    int wf = (int)(vt >> 9 & 3), tf = (int)(vt & 3), nf = (int)(vt >> 5 & 3), pf = (int)(vt >> 7 & 3);
    l.nw = wf ? (int)(vt >> 14 & 7) + 1 : 0;
    l.wsz = esz[wf]; l.uvf = tf; l.nf = nf; l.pf = pf;
    uint32_t o = 0, big = 1;
#define ALIGN(sz) do { uint32_t s_ = (uint32_t)(sz); if (s_ > big) big = s_; o = (o + s_ - 1) & ~(s_ - 1); } while (0)
    if (l.nw) { ALIGN(esz[wf]); l.woff = o; o += (uint32_t)(l.nw * esz[wf]); }
    if (tf) { ALIGN(esz[tf]); l.uvoff = o; o += 2u * (uint32_t)esz[tf]; }
    if (nf) { ALIGN(esz[nf]); l.noff = o; o += 3u * (uint32_t)esz[nf]; }
    if (pf) { ALIGN(esz[pf]); l.poff = o; o += 3u * (uint32_t)esz[pf]; }
#undef ALIGN
    l.size = (o + big - 1) & ~(big - 1);
    return l;
}
static int lay_uv16 = -1, lay_uvf = -1, lay_vc = -1;
#define LIT_LAYOUTS 32
static struct { uint32_t vtype; int id, nw; } lit_lay[LIT_LAYOUTS];
static int nlit_lay;
static int layout_fixed(int fmt)
{
    int *id = fmt == W3D_FMT_UV16 ? &lay_uv16 : fmt == W3D_FMT_UVF ? &lay_uvf : &lay_vc;
    if (*id >= 0) return *id;
    Gxv3dLayout l;
    memset(&l, 0, sizeof l);
    l.col_off = 0xFF;
    l.nrm_scale = l.w_scale = 1.0f;
    if (fmt == W3D_FMT_UV16) {                       /* W3dV16 {u16 u, v; u32 c; s16 x, y, z, pad} */
        l.stride = 16; l.uv_fmt = GXV3D_U16; l.uv_off = 0; l.col_off = 4; l.pos_fmt = GXV3D_S16; l.pos_off = 8;
        l.pos_scale = 1.0f / 32768.0f; l.uv_scale = 1.0f / 32768.0f;
    } else if (fmt == W3D_FMT_UVF) {                 /* W3dVF {f32 u, v; u32 c; s16 x, y, z, pad} */
        l.stride = 20; l.uv_fmt = GXV3D_F32; l.uv_off = 0; l.col_off = 8; l.pos_fmt = GXV3D_S16; l.pos_off = 12;
        l.pos_scale = 1.0f / 32768.0f; l.uv_scale = 1.0f;
    } else {                                         /* W3dVC {f32 u, v; u32 c; f32 x, y, z}: positions as they are */
        l.stride = 24; l.uv_fmt = GXV3D_F32; l.uv_off = 0; l.col_off = 8; l.pos_fmt = GXV3D_F32; l.pos_off = 12;
        l.pos_scale = 1.0f; l.uv_scale = 1.0f;
    }
    gxq_lock();
    *id = gxv3d_layout(&l);
    gxq_unlock();
    return *id;
}
static int layout_lit(uint32_t vtype, int *nw)
{
    for (int i = 0; i < nlit_lay; i++) if (lit_lay[i].vtype == vtype) { *nw = lit_lay[i].nw; return lit_lay[i].id; }
    HLay h = hlay(vtype);
    static const uint8_t f_pos[4] = {GXV3D_NONE, GXV3D_S8, GXV3D_S16, GXV3D_F32};
    static const uint8_t f_uv[4] = {GXV3D_NONE, GXV3D_U8, GXV3D_U16, GXV3D_F32};
    static const float s_pos[4] = {1.0f, 1.0f / 127.0f, 1.0f / 32768.0f, 1.0f};
    static const float s_uv[4] = {1.0f, 1.0f / 128.0f, 1.0f / 32768.0f, 1.0f};
    Gxv3dLayout l;
    memset(&l, 0, sizeof l);
    l.stride = (uint16_t)h.size;
    l.pos_fmt = f_pos[h.pf]; l.pos_off = (uint8_t)h.poff; l.pos_scale = s_pos[h.pf];
    l.uv_fmt = f_uv[h.uvf]; l.uv_off = (uint8_t)h.uvoff; l.uv_scale = s_uv[h.uvf];
    l.nrm_fmt = f_pos[h.nf]; l.nrm_off = (uint8_t)h.noff; l.nrm_scale = s_pos[h.nf];
    l.col_off = 0xFF;                                /* the lit converter carries no vertex colour */
    l.w_count = (uint8_t)h.nw;
    l.w_fmt = h.wsz == 1 ? GXV3D_U8 : h.wsz == 2 ? GXV3D_U16 : h.wsz == 4 ? GXV3D_F32 : GXV3D_NONE;
    l.w_off = (uint8_t)h.woff;
    l.w_scale = h.wsz == 1 ? 1.0f / 128.0f : h.wsz == 2 ? 1.0f / 32768.0f : 1.0f;
#ifdef VITA_GXV_V17
    if (vtype & (1u << 11)) {                        /* SKIN4: bytes 0-3 bone indices, 4-7 weights (u8 /128) */
        l.idx_off = (uint8_t)h.woff;
        l.w_off = (uint8_t)(h.woff + 4u);
        l.w_count = 4;
        l.w_fmt = GXV3D_U8;
        l.w_scale = 1.0f / 128.0f;
    }
#endif
    gxq_lock();
    int id = gxv3d_layout(&l);
    gxq_unlock();
    int nwr = h.nw;
#ifdef VITA_GXV_V17
    if (vtype & (1u << 11)) nwr = -4;            /* SKIN4 marker */
#endif
    if (nlit_lay < LIT_LAYOUTS) { lit_lay[nlit_lay].vtype = vtype; lit_lay[nlit_lay].id = id; lit_lay[nlit_lay].nw = nwr; nlit_lay++; }
    *nw = nwr;
    return id;
}

/* ------------------------------------------------------------------ state */
static uint8_t addr_map(int a) { return a == 2 ? GXV_ADDR_MIRROR : (a == 3 || a == 4) ? GXV_ADDR_CLAMP : GXV_ADDR_WRAP; }
static Gxv3dLights lights_draw;
static int draw_setup(Gxv3dDraw *d, int fmt, uint32_t vtype)
{
    memset(d, 0, sizeof *d);
    memcpy(d->world, world, sizeof world);
    d->ubase = cur.ubase; d->vbase = cur.vbase; d->uscale = cur.uscale;
    d->light = cur.lights ? 2 : (cur.light && fmt != W3D_FMT_LIT) ? 1 : 0;   /* host: LIT vertices ignore light (white) */
    d->lamb = cur.lamb; d->lemis = cur.lemis; d->lemit = cur.lemit;
    int nw = 0;
    d->layout = fmt == W3D_FMT_LIT ? layout_lit(vtype, &nw) : layout_fixed(fmt);
    if (d->layout < 0) return 0;
    if (d->light == 2 || nw) {
        memset(&lights_draw, 0, sizeof lights_draw);
        memcpy(lights_draw.amb, lights_cur.amb, sizeof lights_draw.amb);
        int n = lights_cur.n < cur.lights - 1 ? lights_cur.n : cur.lights - 1;
        lights_draw.n = n < 0 ? 0 : n > 4 ? 4 : n;
        memcpy(lights_draw.dir, lights_cur.dir, sizeof lights_draw.dir);
        memcpy(lights_draw.col, lights_cur.col, sizeof lights_draw.col);
        d->lights = &lights_draw;
    }
    d->variant = nw ? GXV3D_SKIN : d->light == 2 ? GXV3D_LIT : GXV3D_UNLIT;
#ifdef VITA_GXV_V17
    if (nw == -4) { d->variant = GXV3D_SKIN4; n_s4_draw++; }   /* bone_set: s4_fix on the render thread */
    else
#endif
    if (nw) { d->nbones = nbones_cur < nw ? nbones_cur : nw; d->bones = (const float (*)[12])bones; }
    GxvState *g = &d->st;
    if (cur.textured) {
        if (tex_handle < 0) return 0;
        g->tex = tex_handle;
        g->linear = (uint8_t)(tex_filter == 2 || tex_filter == 4 || tex_filter == 6);
        g->addr_u = addr_map(tex_au);
        g->addr_v = addr_map(tex_av);
    }
    if (cur.blend) {
        g->blend = 1;
        g->src = (uint8_t)(cur.src_blend >= 1 && cur.src_blend <= 11 ? cur.src_blend : GXV_BLEND_ONE);
        g->dst = (uint8_t)(cur.dst_blend >= 1 && cur.dst_blend <= 11 ? cur.dst_blend : GXV_BLEND_ZERO);
    }
    int atest = cur.atest;
    n_atest_v[atest & 3]++;
    /* gxv v1.5 (measured 98 -> 34 ms/frame without the discard): an opaque texture (every texel alpha 255) without blending
       passes "alpha > 0" unless the vertex / material alpha is 0 - drop the test so the draw gets the fragment program
       without discard (early depth / HSR). Fading objects blend, so they keep it. */
    if (atest == 1 && cur.textured && tex_aclass == 0 && !cur.blend) {
        if ((cur.lamb >> 24) == 0xFF) { atest = 0; n_at_off++; }   /* material alpha 255: nothing hidden by alpha 0 */
        else n_at_keep++;                                         /* gxm review: hidden / fading material keeps it */
    }
    switch (atest) {
    case 1: g->atest = GXV_AT_GREATER; g->aref = 0; break;
    case 2: g->atest = GXV_AT_GEQUAL; g->aref = 128; break;
    case 3: g->atest = GXV_AT_INTERVAL; g->alo = 1; g->ahi = 127; break;
    default: g->atest = GXV_AT_ALWAYS; break;
    }
    /* (only the sky drawn): the depth buffer is shared with the gxv 2D/host path, which keeps the GE sense
       (depth (1 - zn) / 2, bigger = nearer, cleared to 0, GEQUAL). camera_send negates the projection's z column so
       gxv3d produces that same depth; so the GE tests map as is (LEQUAL against a 0 clear failed almost everything). */
    g->zfunc = cur.ztest == 2 ? GXV_Z_GREATER : cur.ztest ? GXV_Z_GEQUAL : GXV_Z_OFF;
    g->zwrite = (uint8_t)(cur.zwrite != 0);
    g->cull = (uint8_t)(w3d_opt_front ? (cur.cull == 1 ? 2 : cur.cull == 2 ? 1 : 0) : cur.cull);   /* W3dState.cull */
    g->fog = (uint8_t)(cur.fog != 0);
    g->fog_rgba = cur.fog_color;
    g->space = GXV_SPACE_NDC;
    g->color_write = 1;
    return 1;
}

/* ------------------------------------------------------------------ render-thread queue (gxq.c) */
typedef struct { Gxv3dDraw d; Gxv3dLights L; float B[8][12]; } QD3;
static void qd3_fill(QD3 *q, const Gxv3dDraw *d)
{
    q->d = *d;
    if (d->lights) { q->L = *d->lights; q->d.lights = &q->L; }
    if (d->bones && d->nbones > 0) {
        int nb = d->nbones > 8 ? 8 : d->nbones;
        memcpy(q->B, d->bones, sizeof q->B[0] * (size_t)nb);
        q->d.bones = (const float (*)[12])q->B;
    }
}
typedef struct { float m[16], f1, f2; } QCam;
static void x_cam(void *p) { QCam *c = p; gxv3d_set_camera(c->m, c->f1, c->f2); }
typedef struct { QD3 dd; int mesh; unsigned off; int im; unsigned io; uint32_t n; int prim; } QIdx;
static void x_idx(void *p) { QIdx *c = p; s4_fix(&c->dd.d); gxv3d_draw_indexed(c->mesh, c->off, c->im, c->io, c->n, c->prim, &c->dd.d); }
typedef struct { QD3 dd; int mesh; unsigned off; uint32_t n; } QVc;
static void x_vc(void *p) { QVc *c = p; gxv3d_draw(c->mesh, c->off, 0, c->n, GXV3D_TRIS, &c->dd.d); }

/* ------------------------------------------------------------------ camera */
static float cam_last[16], fog1_last, fog2_last;
static int cam_valid;
static void camera_send(void)
{
    const float *m = proj_custom ? proj_cur : cam.proj;
    float f1 = -cam.far_z, f2 = cam.far_z > cam.fog_z ? -1.0f / (cam.far_z - cam.fog_z) : 0.0f;
    if (cam_valid && !memcmp(m, cam_last, sizeof cam_last) && f1 == fog1_last && f2 == fog2_last) return;
    memcpy(cam_last, m, sizeof cam_last);
    fog1_last = f1;
    fog2_last = f2;
    cam_valid = 1;
    float mz[16];                                    /* clip z -> -z: GXM depth (1 - zn) / 2 = the GE sense (draw_setup) */
    memcpy(mz, m, sizeof mz);
    mz[2] = -mz[2]; mz[6] = -mz[6]; mz[10] = -mz[10]; mz[14] = -mz[14];
    if (gxq_on()) {
        QCam *c = gxq_alloc(x_cam, sizeof *c);
        memcpy(c->m, mz, sizeof c->m); c->f1 = f1; c->f2 = f2;
        gxq_commit();
    } else gxv3d_set_camera(mz, f1, f2);
}

/* ------------------------------------------------------------------ the w3d_be_* interface */
int w3d_be_target(void)
{
    uint32_t fb = hle_render_cur_fb(), scr = hle_render_screen_raster();
    return !(scr && fb && fb != scr);               /* a mirror / render-target camera: not the screen */
}

int w3d_be_begin(const W3dCam *c)
{
    if (!w3d_defer_flushing && !w3d_be_target()) return 0;
    if (g3d_on <= 0) return 0;
    cam = *c;
    n_atomics++;
    vita_gx_flush();                                 /* 2D / host-path 3D batch before the GPU 3D */
    uint32_t f = gxv_epoch();
    if (f != cur_frame_tag) { cur_frame_tag = f; cam_valid = 0; }
    ep_last_frame = f;                               /* this epoch draws in frame f */
    camera_send();
    return 1;
}
void w3d_be_end(void) {}
void w3d_be_world(const float m[12]) { memcpy(world, m, sizeof world); }

/* 066 (wave 2 item 4): the texture descriptor memo of a frame - raster -> (alpha class, gxv handle), valid for the gxv
   frame it was made in and while vita_gx_tex_gen() (hle_raster_vita.c: bumped at every gxv texture destroy and raster
   forget) is unchanged. A hit skips the alpha-class and handle caches (6 guest reads, 2 hashes, the T3D clock), as the
   PSP's per-flush BB_TEXC. Misses and negative answers go the old way. HLE_W3D_TEXMEMO=0: off (065).
   (measured: 59 % hits - most textures are bound once per frame): HLE_W3D_TEXMEMO=2 (default) keeps an entry across
   frames, validated like the alpha-class / handle caches by the raster's pixel / palette / original-pixel words
   (3 guest reads) and vita_gx_tex_gen(); =1: the 066 per-frame memo. */
uint32_t vita_gx_tex_gen(void);
uint32_t vita_gx_tex_gen_r(uint32_t raster);   /* 075: per raster (hle_raster_vita.c HLE_TEX_RGEN) */
#define TM_N 512
static struct { uint32_t raster, frame, gen, pix, pal, opix; int aclass, handle; } tmemo[TM_N];
static int tm_on = -1;
static uint64_t n_tm_hit, n_tm_miss;
int w3d_be_texture(uint32_t raster, int filter, int au, int av, int *aclass)
{
    *aclass = 0;
    tex_raster = raster;
    tex_filter = filter;
    tex_au = au;
    tex_av = av;
    tex_handle = 0;
    if (!raster) return 1;
    if (tm_on < 0) {
        const char *e = getenv("HLE_W3D_TEXMEMO");
        tm_on = e && *e ? atoi(e) : 2;
        if (tm_on < 0 || tm_on > 2) tm_on = 2;
        LOG("world3d vita: HLE_W3D_TEXMEMO=%d (066: texture descriptors memoised per frame; 067: 2 = across frames, "
            "checked by the raster words)\n", tm_on);
    }
    unsigned ix = (raster >> 4 ^ raster >> 13) & (TM_N - 1);
    uint32_t fr = 0, gen = 0;
    if (tm_on) {
        fr = tm_on == 1 ? gxv_epoch() : 0; gen = vita_gx_tex_gen_r(raster);
        if (tmemo[ix].raster == raster && tmemo[ix].frame == fr && tmemo[ix].gen == gen &&
            (tm_on == 1 || (tmemo[ix].pix == gw(raster + 0x04) && tmemo[ix].pal == gw(raster + 0x08) &&
                            tmemo[ix].opix == gw(raster + 0x24)))) {
            n_tm_hit++;
            *aclass = tex_aclass = tmemo[ix].aclass;
            tex_handle = tmemo[ix].handle;
            return 1;
        }
        n_tm_miss++;
    }
    int a = hle_raster_alpha_class(raster);
    if (a < 0) { n_skip_tex++; return 0; }
    *aclass = a;
    tex_aclass = a;
    T3D(vita_t_w3d_tex, tex_handle = vita_gx_tex(raster));
    if (tex_handle < 0) { n_skip_tex++; return 0; }
    if (tm_on && gen == vita_gx_tex_gen_r(raster)) {  /* 075: this raster's texture did not go away meanwhile */
        tmemo[ix].raster = raster; tmemo[ix].frame = fr; tmemo[ix].gen = gen;
        tmemo[ix].aclass = a; tmemo[ix].handle = tex_handle;
        tmemo[ix].pix = gw(raster + 0x04); tmemo[ix].pal = gw(raster + 0x08); tmemo[ix].opix = gw(raster + 0x24);
    }
    return 1;
}

void w3d_be_state(const W3dState *st) { cur = *st; }

void *w3d_be_alloc(uint32_t bytes)
{
    if (g3d_on <= 0) {
        static void *s; static uint32_t sn;
        if (bytes > sn) { free(s); s = malloc(bytes); sn = s ? bytes : 0; }
        return s;
    }
    int m;
    unsigned off;
    void *p = ring_alloc((bytes + 15u) & ~15u, &m, &off);
    if (p) reg_add(p, bytes, m, off, cur_frame_tag ? cur_frame_tag : gxv_epoch());
    return p;
}

void w3d_be_proj(const float *p)
{
    if (p) { memcpy(proj_cur, p, sizeof proj_cur); proj_custom = 1; }
    else proj_custom = 0;
    if (g3d_on > 0) camera_send();
}
void w3d_be_lights(const W3dLights *l) { lights_cur = *l; }
void w3d_be_bones(int n, const float (*m)[12])
{
    nbones_cur = n > 8 ? 8 : n;
    memcpy(bones, m, sizeof bones[0] * (size_t)nbones_cur);
}

/* the sub-list's PRIM words: one draw each, the vertex index advancing after every PRIM (as the GE) */
/* the index unroll + draws of run_prims (render thread when the queue is on): all PRIM words of the (sub-)list ->
   one u16 triangle list in this frame's memory -> one indexed draw (per-draw uniforms once per mesh). Strips are
   unrolled with the GE's alternating winding (as hle_w3d_host.c run_prims): odd triangles (b, a, c). Unroll
   into a CACHED buffer, then one memcpy into the uncached ring. */
typedef struct { QD3 dd; int mesh; unsigned off; int im; unsigned io; uint16_t *ring; uint32_t k, n; uint32_t words[]; } QPrims;
static void x_prims(void *p)
{
    QPrims *c = p;
    s4_fix(&c->dd.d);
    static uint16_t ixbuf[3u * 21845u];
    uint32_t ntri = 0;
    for (uint32_t i = 0; i < c->n; i++) {
        uint32_t w = c->words[i], cmd = w >> 24;
        if (cmd == 0x0B) break;
        if (cmd != 0x04) continue;
        uint32_t cnt = w & 0xFFFF, prim = w >> 16 & 7;
        if (prim == 3) ntri += cnt / 3;
        else if (prim == 4 && cnt >= 3) ntri += cnt - 2;
    }
    uint16_t *ix = ntri * 3u <= sizeof ixbuf / sizeof ixbuf[0] ? ixbuf : c->ring;
    uint32_t q = 0, kk = c->k;
    for (uint32_t i = 0; i < c->n; i++) {
        uint32_t w = c->words[i], cmd = w >> 24;
        if (cmd == 0x0B) break;
        if (cmd != 0x04) continue;
        uint32_t cnt = w & 0xFFFF, prim = w >> 16 & 7;
        if (prim == 3) {
            for (uint32_t j = 0; j + 2 < cnt; j += 3) {
                ix[q++] = (uint16_t)(kk + j); ix[q++] = (uint16_t)(kk + j + 1); ix[q++] = (uint16_t)(kk + j + 2);
            }
        } else if (prim == 4) {
            for (uint32_t j = 2; j < cnt; j++) {
                uint16_t a = (uint16_t)(kk + j - 2), b = (uint16_t)(kk + j - 1), cc = (uint16_t)(kk + j);
                if ((j - 2) & 1) { ix[q++] = b; ix[q++] = a; ix[q++] = cc; }
                else { ix[q++] = a; ix[q++] = b; ix[q++] = cc; }
            }
        }
        kk += cnt;                                   /* the GE advances the vertex address after each PRIM */
    }
    if (ix != c->ring) memcpy(c->ring, ix, (size_t)q * 2u);
    for (uint32_t s0 = 0; s0 < q; s0 += 65535u - 65535u % 3u) {   /* a draw takes at most 65535 indices */
        uint32_t nn = q - s0 < 65535u - 65535u % 3u ? q - s0 : 65535u - 65535u % 3u;
        gxv3d_draw_indexed(c->mesh, c->off, c->im, c->io + s0 * 2u, nn, GXV3D_TRIS, &c->dd.d);
    }
}

/* ------------------------------------------------------------------ 064: building draws batched for the render thread
   measured: the main core is the limit (97 % busy; w3d flush 12.5 ms/iteration while driving); the render thread on core 1
   is ~20 % busy. A whole-mesh building draw of a flush (hle_w3d.c sets w3d_be_words_stable: the sub-list lives in
   the vertex cache, pinned until the GPU is done with the frame) no longer scans and copies its PRIM words on the main
   core nor sends a ~0.6 KB closure: it adds a compact item (draw state + the words' pointer + an index block sized by
   the entry's triangle count) to one open gxq entry; the render thread unrolls the indices and draws the whole batch
   with gxv3d_draw_list. The entry is committed before any other gxq entry (gxq_set_pre_alloc), at a sync and at the
   end of the flush (w3d_be_kick), so the queue order is unchanged. Lit / skinned / lights / bones / ranges: as before.
   HLE_W3D_BATCH=0: off (every draw its own closure, the 063 path). */
int w3d_be_words_stable;
typedef struct { Gxv3dDraw d; Gxv3dLights L; int mesh; unsigned off; int im; unsigned io; uint16_t *ring; const uint32_t *words; uint32_t n, cap; } BItem;
typedef struct { uint32_t n, pad; BItem it[]; } QBat;
#define BAT_MAX 64
static QBat *bat;
static int bat_on_ = -1;
/* 066: lit / skinned whole-mesh draws (hle_w3d_lit.c sets w3d_be_words_stable around them: the sub-list lives in
   the atomic's vertex-cache entry, pinned like a building's) join the batch too - the item carries a copy of the
   lights (Gxv3dDraw.lights points at it); SKIN4 takes the palette handle on the render thread (s4_fix per item: the
   palette entry commits the open batch first, so every item of a batch follows its own palette). 8-bone groups
   (Gxv3dDraw.bones) keep the old path. HLE_W3D_BATCH_LIT=0: lit draws as in 065. */
static int bat_lit_;
static uint64_t n_bat_lit;
static uint64_t n_bat, n_bat_items, n_bat_trunc, n_bat_nofit;
static volatile uint64_t n_bat_rt_items;
static void bat_submit(void)
{
    if (!bat) return;
    QBat *b = bat;
    bat = NULL;
    gxq_commit_size((uint32_t)(sizeof *b + (size_t)b->n * sizeof b->it[0]));
    n_bat++;
}
static int bat_on(void)
{
    if (bat_on_ < 0) {
        const char *e = getenv("HLE_W3D_BATCH");
        bat_on_ = (e && *e ? atoi(e) != 0 : 1) && gxq_on();
        if (bat_on_) gxq_set_pre_alloc(bat_submit);
        const char *el = getenv("HLE_W3D_BATCH_LIT");
        bat_lit_ = bat_on_ > 0 && (el && *el ? atoi(el) != 0 : 1);
        LOG("world3d vita: HLE_W3D_BATCH_LIT=%d (066: lit / SKIN4 whole-mesh draws batched too)\n", bat_lit_);
        LOG("world3d vita: HLE_W3D_BATCH=%d (whole-mesh building draws of a flush batched, unrolled and drawn with "
            "gxv3d_draw_list on the render thread)\n", bat_on_);
    }
    return bat_on_ > 0;
}
static void x_batch(void *p)                         /* render thread */
{
    QBat *b = p;
    static uint16_t ixb[3u * 21845u];
    static Gxv3dItem li[2 * BAT_MAX];
    unsigned nl = 0;
    for (uint32_t t = 0; t < b->n; t++) {
        BItem *c = &b->it[t];
        s4_fix(&c->d);                               /* 066: SKIN4 items - the palette uploaded before this batch */
        uint32_t lim = c->cap * 3u;
        uint16_t *ix = lim <= sizeof ixb / sizeof ixb[0] ? ixb : c->ring;
        uint32_t q = 0, kk = 0;
        int trunc = 0;
        for (uint32_t i = 0; i < c->n && !trunc; i++) {
            uint32_t w = c->words[i], cmd = w >> 24;
            if (cmd == 0x0B) break;
            if (cmd != 0x04) continue;
            uint32_t cnt = w & 0xFFFF, prim = w >> 16 & 7;
            if (prim == 3) {
                for (uint32_t j = 0; j + 2 < cnt; j += 3) {
                    if (q + 3 > lim) { trunc = 1; break; }
                    ix[q++] = (uint16_t)(kk + j); ix[q++] = (uint16_t)(kk + j + 1); ix[q++] = (uint16_t)(kk + j + 2);
                }
            } else if (prim == 4) {
                for (uint32_t j = 2; j < cnt; j++) {
                    if (q + 3 > lim) { trunc = 1; break; }
                    uint16_t a = (uint16_t)(kk + j - 2), bb = (uint16_t)(kk + j - 1), cc = (uint16_t)(kk + j);
                    if ((j - 2) & 1) { ix[q++] = bb; ix[q++] = a; ix[q++] = cc; }
                    else { ix[q++] = a; ix[q++] = bb; ix[q++] = cc; }
                }
            }
            kk += cnt;
        }
        if (trunc) n_bat_trunc++;
        if (!q) continue;
        if (ix != c->ring) memcpy(c->ring, ix, (size_t)q * 2u);
        for (uint32_t s0 = 0; s0 < q; s0 += 65535u - 65535u % 3u) {
            uint32_t nn = q - s0 < 65535u - 65535u % 3u ? q - s0 : 65535u - 65535u % 3u;
            if (nl == sizeof li / sizeof li[0]) { gxv3d_draw_list(li, nl); nl = 0; }
            Gxv3dItem *it = &li[nl++];
            it->mesh = c->mesh; it->byte_off = c->off; it->first_vertex = 0;
            it->idx_mesh = c->im; it->idx_byte_off = c->io + s0 * 2u;
            it->count = nn; it->prim = GXV3D_TRIS; it->d = &c->d;
        }
    }
    if (nl) gxv3d_draw_list(li, nl);
    n_bat_rt_items += b->n;
}
/* 1 = drawn through the batch; 0 = take the old path */
static int bat_draw(const W3dMeshView *m, int mesh, unsigned off)
{
    if (!bat) {
        bat = gxq_alloc(x_batch, (uint32_t)(sizeof *bat + BAT_MAX * sizeof bat->it[0]));
        bat->n = 0;
    }
    BItem *c = &bat->it[bat->n];
    if (!draw_setup(&c->d, m->fmt, m->vtype)) return -1;
    if (c->d.bones || ((c->d.lights || c->d.variant != GXV3D_UNLIT) && !bat_lit_)) { n_bat_nofit++; return 0; }
    if (c->d.lights) { c->L = *c->d.lights; c->d.lights = &c->L; }
    if (c->d.lights || c->d.variant != GXV3D_UNLIT) n_bat_lit++;
    uint32_t cap = m->ntris + (m->ntris >> 3) + 16u;
    int im;
    unsigned io;
    uint16_t *ring = ring_alloc((cap * 6u + 15u) & ~15u, &im, &io);
    if (!ring) { n_nolocate++; return -1; }
    c->mesh = mesh; c->off = off; c->im = im; c->io = io; c->ring = ring;
    c->words = m->sub + 1; c->n = m->nsub - 1; c->cap = cap;
    n_draws += (cap * 3u + 65531u) / 65532u;
    n_bat_items++;
    if (++bat->n == BAT_MAX) bat_submit();
    return 1;
}

static void run_prims(const W3dMeshView *m, const uint8_t *verts, uint32_t k, const uint32_t *words, uint32_t n)
{
    int mesh;
    unsigned off;
    uint32_t stride = m->fmt == W3D_FMT_UV16 ? 16u : m->fmt == W3D_FMT_UVF ? 20u : hlay(m->vtype).size;
    if (!locate(verts, (m->nverts ? m->nverts : 1u) * stride, &mesh, &off) &&
        !to_gpu(verts, (m->nverts ? m->nverts : 1u) * stride, &mesh, &off)) { n_nolocate++; return; }
    if (w3d_be_words_stable && k == 0 && words == m->sub + 1 && n == m->nsub - 1 && m->ntris && gxq_on() && bat_on()) {
        int r = bat_draw(m, mesh, off);              /* 064 */
        if (r) return;
    }
    Gxv3dDraw d;
    if (!draw_setup(&d, m->fmt, m->vtype)) return;
    /* all PRIM words of the (sub-)list -> one u16 triangle list in this frame's memory -> one indexed draw: the
       per-draw uniforms (world, lights, bones) are sent once per mesh, not once per strip. Strips are unrolled with
       the GE's alternating winding (as hle_w3d_host.c run_prims): odd triangles (b, a, c). */
    static uint32_t wbuf[4096];                      /* the PRIM words live in the uncached vertex cache: */
    if (n <= 4096u) { memcpy(wbuf, words, (size_t)n * 4u); words = wbuf; }   /* read them once, not twice */
    uint32_t ntri = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t w = words[i], cmd = w >> 24;
        if (cmd == 0x0B) break;
        if (cmd != 0x04) continue;
        uint32_t cnt = w & 0xFFFF, prim = w >> 16 & 7;
        if (prim == 3) ntri += cnt / 3;
        else if (prim == 4 && cnt >= 3) ntri += cnt - 2;
    }
    if (!ntri) return;
    int im;
    unsigned io;
    uint16_t *ring = ring_alloc((ntri * 6u + 15u) & ~15u, &im, &io);
    if (!ring) { n_nolocate++; return; }
    uint32_t qn = ntri * 3u;
    n_draws += (qn + 65531u) / 65532u;
    if (gxq_on()) {
        QPrims *c = gxq_alloc(x_prims, (uint32_t)(sizeof *c + (size_t)n * 4u));
        qd3_fill(&c->dd, &d);
        c->mesh = mesh; c->off = off; c->im = im; c->io = io; c->ring = ring; c->k = k; c->n = n;
        memcpy(c->words, words, (size_t)n * 4u);
        gxq_commit();
        return;
    }
    QPrims *c = alloca(sizeof *c + (size_t)n * 4u);
    c->dd.d = d; c->mesh = mesh; c->off = off; c->im = im; c->io = io; c->ring = ring; c->k = k; c->n = n;
    memcpy(c->words, words, (size_t)n * 4u);
    x_prims(c);
}

void w3d_be_mesh(const W3dMeshView *m, const uint8_t *override)
{
    n_meshes++;
    T3D(vita_t_w3d_draw, run_prims(m, override ? override : m->verts, 0, m->sub + 1, m->nsub - 1));
}

void w3d_be_range(const W3dMeshView *m, const uint8_t *override, uint32_t first_vert, const uint32_t *prims,
                  uint32_t nprims)
{
    n_ranges++;
    T3D(vita_t_w3d_draw, run_prims(m, override ? override : m->verts, first_vert, prims, nprims));
}

static void draw_indexed_gpu(const W3dMeshView *m, const uint8_t *verts, int idx_mesh, unsigned idx_off, int n)
{
    int mesh;
    unsigned off;
    uint32_t stride = m->fmt == W3D_FMT_UV16 ? 16u : m->fmt == W3D_FMT_UVF ? 20u : hlay(m->vtype).size;
    if (!locate(verts, (m->nverts ? m->nverts : 1u) * stride, &mesh, &off) &&
        !to_gpu(verts, (m->nverts ? m->nverts : 1u) * stride, &mesh, &off)) { n_nolocate++; return; }
    Gxv3dDraw d;
    if (!draw_setup(&d, m->fmt, m->vtype)) return;
    if (gxq_on()) {
        QIdx *c = gxq_alloc(x_idx, sizeof *c);
        qd3_fill(&c->dd, &d);
        c->mesh = mesh; c->off = off; c->im = idx_mesh; c->io = idx_off; c->n = (uint32_t)n; c->prim = GXV3D_TRIS;
        gxq_commit();
    } else { s4_fix(&d); gxv3d_draw_indexed(mesh, off, idx_mesh, idx_off, (unsigned)n, GXV3D_TRIS, &d); }
    n_draws++;
    n_idx += (uint64_t)n / 3;
}

const void *w3d_be_indexed(const W3dMeshView *m, const uint8_t *override, const uint16_t *idx, int n)
{
    if (g3d_on <= 0 || n <= 0) return NULL;
    int im;
    unsigned io;
    uint16_t *c = ring_alloc(((unsigned)n * 2u + 15u) & ~15u, &im, &io);
    if (!c) return NULL;
    memcpy(c, idx, (size_t)n * 2u);
    reg_add(c, (uint32_t)n * 2u, im, io, cur_frame_tag);
    T3D(vita_t_w3d_draw, draw_indexed_gpu(m, override ? override : m->verts, im, io, n));
    return c;                                       /* drawn again by w3d_be_indexed_again (same frame) */
}

void w3d_be_indexed_again(const W3dMeshView *m, const uint8_t *override, const void *copy, int n)
{
    int im;
    unsigned io;
    if (!copy || !locate(copy, (uint32_t)n * 2u, &im, &io)) return;
    T3D(vita_t_w3d_draw, draw_indexed_gpu(m, override ? override : m->verts, im, io, n));
}

static void draw_vc(int mesh, unsigned off, int n)
{
    Gxv3dDraw d;
    if (!draw_setup(&d, 3 /* W3dVC */, 0)) return;
    if (gxq_on()) {
        QVc *c = gxq_alloc(x_vc, sizeof *c);
        qd3_fill(&c->dd, &d);
        c->mesh = mesh; c->off = off; c->n = (uint32_t)n;
        gxq_commit();
    } else gxv3d_draw(mesh, off, 0, (unsigned)n, GXV3D_TRIS, &d);
    n_draws++;
    n_cpu += (uint64_t)n / 3;
}

const void *w3d_be_tris(const W3dVC *v, int n)
{
    if (g3d_on <= 0 || n <= 0) return NULL;
    int mesh;
    unsigned off;
    void *c = ring_alloc(((unsigned)n * (unsigned)sizeof *v + 15u) & ~15u, &mesh, &off);
    if (!c) return NULL;
    memcpy(c, v, (size_t)n * sizeof *v);
    reg_add(c, (uint32_t)n * (uint32_t)sizeof *v, mesh, off, cur_frame_tag);
    T3D(vita_t_w3d_draw, draw_vc(mesh, off, n));
    return c;
}

void w3d_be_tris_again(const void *copy, int n)
{
    int mesh;
    unsigned off;
    if (copy && locate(copy, (uint32_t)n * (uint32_t)sizeof(W3dVC), &mesh, &off)) draw_vc(mesh, off, n);
}

void w3d_be_prims(uint32_t vtype, const void *verts, int n)
{
    W3dMeshView mv;
    memset(&mv, 0, sizeof mv);
    mv.verts = verts;
    mv.fmt = W3D_FMT_LIT;
    mv.vtype = vtype;
    mv.nverts = (uint32_t)n;
    uint32_t prim = 0x04000000u | 3u << 16 | ((uint32_t)n & 0xFFFF);
    n_cpu += (uint64_t)n / 3;
    T3D(vita_t_w3d_draw, run_prims(&mv, verts, 0, &prim, 1));
}

/* w3d_me: the ME's operations are replayed on the main thread through this back-end (as on the host) */
int w3d_be_tex_desc(uint32_t raster, int filter, int au, int av, W3mTex *d)
{
    memset(d, 0, sizeof *d);
    d->textured = raster != 0;
    if (raster) {
        int a = hle_raster_alpha_class(raster);
        if (a < 0) return 0;
        d->acl = (uint32_t)a;
    }
    d->ok = 1;
    d->tbp = raster;
    d->psm_swz_exp = ((uint32_t)filter & 0xFF) | ((uint32_t)au & 0xFF) << 8 | ((uint32_t)av & 0xFF) << 16;
    return 1;
}
void w3d_be_hold(int on) { (void)on; }
void w3d_be_forget(void) {}
int w3d_be_seg(const uint32_t *seg) { (void)seg; return 1; }
int w3d_be_me_selftest(char *why, int why_n)
{
    snprintf(why, (size_t)why_n, "not needed on the Vita (operations replayed, no GE words)");
    return 1;
}
const uint32_t *w3d_be_global_template(int *n) { *n = 0; return NULL; }

extern int vita_g3d_ring_mb;
/* one log line per profile window (hle_raster_vita.c, every 64 frames): this back-end's counters since the last */
void vita_w3d_prof(double frames)
{
    static uint64_t a0, m0, r0, d0, i0, c0, s0, l0;
    static unsigned nrep;                            /* the ME builder's waits (cumulative), every 8 windows - */
    if (frames > 0 && (++nrep & 7u) == 0) w3dme_report();   /* the exit report never runs when the player leaves by HOME */
    if (frames > 0)
        LOG("vita prof w3d: %.0f atomics, %.0f meshes, %.0f ranges, %.0f GPU draws, %.0f indexed + %.0f CPU-path tris, "
            "%.0f tex skips, %.0f not located per frame; epoch %u (%llu advances); ring peak %u KB/frame of %d MB, "
            "%llu ring alloc failures; alpha test dropped (opaque) %llu, kept (material alpha < 255) %llu; "
            "atest values 0/1/2/3: %llu/%llu/%llu/%llu; arena mirror %llu KB total, audit diff %llu B\n", (double)(n_atomics - a0) / frames,
            (double)(n_meshes - m0) / frames, (double)(n_ranges - r0) / frames, (double)(n_draws - d0) / frames,
            (double)(n_idx - i0) / frames, (double)(n_cpu - c0) / frames, (double)(n_skip_tex - s0) / frames,
            (double)(n_nolocate - l0) / frames, ep, (unsigned long long)n_ep_adv, ring_peak >> 10, vita_g3d_ring_mb,
            (unsigned long long)n_ring_fail, (unsigned long long)n_at_off,
            (unsigned long long)n_at_keep, (unsigned long long)n_atest_v[0], (unsigned long long)n_atest_v[1],
            (unsigned long long)n_atest_v[2], (unsigned long long)n_atest_v[3],
            (unsigned long long)(n_mirror_bytes >> 10), (unsigned long long)arena_audit());
    if (frames > 0 && bat_on_ > 0) {
        static uint64_t b0, bi0, bt0, bn0, bl0;
        LOG("vita prof w3d batch: %.1f batches, %.1f whole-mesh draws batched per frame (render thread drew %llu items in "
            "all), %llu truncated index blocks, %llu not batchable (8-bone / lit with HLE_W3D_BATCH_LIT=0); "
            "066: %.1f lit / SKIN4 items per frame\n", (double)(n_bat - b0) / frames,
            (double)(n_bat_items - bi0) / frames, (unsigned long long)n_bat_rt_items, (unsigned long long)n_bat_trunc,
            (unsigned long long)n_bat_nofit, (double)(n_bat_lit - bl0) / frames);
        if (tm_on > 0) LOG("vita prof w3d texmemo (066): %llu hits, %llu misses in all\n", (unsigned long long)n_tm_hit,
                           (unsigned long long)n_tm_miss);
        b0 = n_bat; bi0 = n_bat_items; bt0 = n_bat_trunc; bn0 = n_bat_nofit; bl0 = n_bat_lit;
        (void)bt0; (void)bn0;
    }
    ring_peak = 0;
    a0 = n_atomics; m0 = n_meshes; r0 = n_ranges; d0 = n_draws; i0 = n_idx; c0 = n_cpu; s0 = n_skip_tex; l0 = n_nolocate;
}

void vita_w3d_shutdown(void)
{
    if (g3d_on > 0) gxv3d_shutdown();
    g3d_on = 0;
}

void w3d_be_report(void)
{
    LOG("world3d vita (gxv3d): %llu atomics, %llu meshes, %llu ranges, %llu GPU draws, %llu indexed + %llu CPU-path "
        "triangles, %llu texture skips, %llu blocks not in GPU memory, epoch %u (%llu advances), %d layouts\n",
        (unsigned long long)n_atomics, (unsigned long long)n_meshes, (unsigned long long)n_ranges,
        (unsigned long long)n_draws, (unsigned long long)n_idx, (unsigned long long)n_cpu,
        (unsigned long long)n_skip_tex, (unsigned long long)n_nolocate, ep, (unsigned long long)n_ep_adv,
        nlit_lay + (lay_uv16 >= 0) + (lay_uvf >= 0) + (lay_vc >= 0));
}
