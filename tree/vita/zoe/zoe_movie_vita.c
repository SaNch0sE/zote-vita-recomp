/* zoe_movie_vita.c - the movies' pictures from the Vita's H.264 decoder (the player itself: src/zoe_movie.c).
 *
 * A thread on core 1, below the drawing, decodes ahead: the hardware writes RGBA into video memory, the thread puts it into
 * the game's order of blocks in normal memory. The game's thread only copies a finished picture. */
#include <malloc.h>
#include <string.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/sysmodule.h>
#include <psp2/videodec.h>
#include "hle.h"
#include "zoe_movie.h"

#define READY 4u                                         /* pictures decoded ahead: 160 ms */
#define REFS 3u                                          /* tools/movies.py */
#define ALIGN(x, a) (((x) + (a) - 1) & ~((a) - 1))

static const ZoeMovie *movie;
static SceUID mem[3] = {-1, -1, -1}, full = -1, empty = -1, thread = -1;
static SceAvcdecCtrl dec;
static int library, decoder;
static uint8_t *unit, *shown, *ready[READY];             /* a unit of the file, the hardware's picture, finished ones */
static volatile int quit, failed;
static uint32_t take, picture_bytes;
static struct { uint32_t n, max_us; uint64_t decode_us, order_us, wait_us; } t;

static void *block(int i, const char *name, SceKernelMemBlockType type, uint32_t bytes)
{
    void *p = NULL;
    mem[i] = sceKernelAllocMemBlock(name, type, bytes, NULL);
    if (mem[i] < 0 || sceKernelGetMemBlockBase(mem[i], &p) < 0) { LOG("movie: %s, %u KB: %08x\n", name, (unsigned)(bytes >> 10), (unsigned)mem[i]); return NULL; }
    return p;
}

static int work(SceSize n, void *p)
{
    uint32_t put = 0;
    (void)n; (void)p;
    for (uint32_t i = 0; i < movie->n; i++) {
        sceKernelWaitSema(empty, 1, NULL);
        if (quit) return 0;
        uint64_t a = sceKernelGetProcessTimeWide();
        SceAvcdecAu au;
        SceAvcdecPicture pic, *pics = &pic;
        SceAvcdecArrayPicture out = {0, 1, &pics};
        memset(&au, 0xFF, sizeof au);
        memset(&pic, 0, sizeof pic);
        au.es.pBuf = unit;
        au.es.size = movie->size[i];
        pic.size = sizeof pic;
        pic.frame.pixelType = SCE_AVCDEC_PIXELFORMAT_RGBA8888;
        pic.frame.framePitch = pic.frame.frameWidth = movie->w;
        pic.frame.frameHeight = movie->h;
        pic.frame.opt.rgba.alpha = 0x80;
        pic.frame.pPicture[0] = shown;
        int r = fread(unit, 1, movie->size[i], movie->f) == movie->size[i] ? sceAvcdecDecode(&dec, &au, &out) : -1;
        if (r < 0 || out.numOfOutput != 1) {
            LOG("movie: unit %u: %08x, %u pictures\n", (unsigned)i, (unsigned)r, (unsigned)out.numOfOutput);
            failed = 1;
            sceKernelSignalSema(full, 1);
            return 0;
        }
        uint64_t b = sceKernelGetProcessTimeWide();
        for (uint32_t row = 0; row < movie->h / 16; row++)
            zoe_movie_blocks(ready[put], shown + row * 16 * movie->w * 4, movie->w * 4, movie->w, movie->h, row);
        put = (put + 1) % READY;
        uint64_t e = sceKernelGetProcessTimeWide();
        t.n++;
        t.decode_us += b - a;
        t.order_us += e - b;
        if (e - a > t.max_us) t.max_us = (uint32_t)(e - a);
        sceKernelSignalSema(full, 1);
    }
    return 0;
}

int zoe_movie_dec_open(const ZoeMovie *m)
{
    SceVideodecQueryInitInfoHwAvcdec init = {sizeof init, m->w, m->h, REFS, 1};
    SceAvcdecQueryDecoderInfo want = {m->w, m->h, REFS};
    SceAvcdecDecoderInfo need = {0};
    int r;
    movie = m;
    picture_bytes = m->w * m->h * 4;
    quit = failed = 0;
    take = 0;
    memset(&t, 0, sizeof t);
    memset(&dec, 0, sizeof dec);
    if (sceSysmoduleIsLoaded(SCE_SYSMODULE_AVCDEC) != SCE_SYSMODULE_LOADED && (r = sceSysmoduleLoadModule(SCE_SYSMODULE_AVCDEC)) < 0) goto bad;
    if ((r = sceVideodecInitLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC, &init)) < 0) goto bad;
    library = 1;
    if ((r = sceAvcdecQueryDecoderMemSize(SCE_VIDEODEC_TYPE_HW_AVCDEC, &want, &need)) < 0) goto bad;
    dec.frameBuf.size = need.frameMemSize;
    r = -1;
    dec.frameBuf.pBuf = block(0, "zoe_movie_dec", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, ALIGN(need.frameMemSize, 0x100000u));
    shown = block(1, "zoe_movie_pic", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, ALIGN(picture_bytes, 0x40000u));
    ready[0] = block(2, "zoe_movie_ready", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, ALIGN(picture_bytes * READY, 0x1000u));
    unit = memalign(64, ALIGN(m->largest, 64u));
    if (!dec.frameBuf.pBuf || !shown || !ready[0] || !unit) goto bad;
    for (uint32_t i = 1; i < READY; i++) ready[i] = ready[0] + i * picture_bytes;
    if ((r = sceAvcdecCreateDecoder(SCE_VIDEODEC_TYPE_HW_AVCDEC, &dec, &want)) < 0) goto bad;
    decoder = 1;
    full = sceKernelCreateSema("zoe_movie_full", 0, 0, READY + 1, NULL);
    empty = sceKernelCreateSema("zoe_movie_empty", 0, READY, READY + 1, NULL);
    thread = sceKernelCreateThread("zoe_movie", work, 0x10000100 + 8, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
    if (full < 0 || empty < 0 || thread < 0 || (r = sceKernelStartThread(thread, 0, NULL)) < 0) goto bad;
    return 0;
bad:
    LOG("movie: the decoder did not start: %08x\n", (unsigned)r);
    zoe_movie_dec_close();
    return -1;
}

int zoe_movie_dec_picture(uint8_t *to)
{
    SceUInt patience = 2000000;
    uint64_t a = sceKernelGetProcessTimeWide();
    if (failed || sceKernelWaitSema(full, 1, &patience) < 0 || failed) return -1;
    t.wait_us += sceKernelGetProcessTimeWide() - a;
    memcpy(to, ready[take], picture_bytes);
    take = (take + 1) % READY;
    sceKernelSignalSema(empty, 1);
    return 0;
}

void zoe_movie_dec_close(void)
{
    if (thread >= 0) {
        quit = 1;
        sceKernelSignalSema(empty, 1);
        sceKernelWaitThreadEnd(thread, NULL, NULL);
        sceKernelDeleteThread(thread);
    }
    if (full >= 0) sceKernelDeleteSema(full);
    if (empty >= 0) sceKernelDeleteSema(empty);
    if (decoder) sceAvcdecDeleteDecoder(&dec);
    if (library) sceVideodecTermLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC);
    for (int i = 0; i < 3; i++) { if (mem[i] >= 0) sceKernelFreeMemBlock(mem[i]); mem[i] = -1; }
    free(unit);
    unit = NULL;
    thread = full = empty = -1;
    decoder = library = 0;
    if (t.n) LOG("movie: %u pictures decoded, on average %u us in the decoder, %u us to put in order, at most %u together; the game waited %u us each\n",
                 (unsigned)t.n, (unsigned)(t.decode_us / t.n), (unsigned)(t.order_us / t.n), (unsigned)t.max_us, (unsigned)(t.wait_us / t.n));
}
