/* zoe_movie_vita.c - the movies' pictures from the Vita's H.264 decoder (the player itself: src/zoe_movie.c).
 *
 * A thread on core 1, below the drawing, decodes ahead: the hardware writes RGBA into video memory and the GPU draws it from
 * there. No program touches the pixels (reading video memory took 100 ms a picture): the game gets a stamp in each block
 * instead, which the drawing knows (zoe_draw.c, image). */
#include <malloc.h>
#include <string.h>
#include <psp2/gxm.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/videodec.h>
#include "hle.h"
#include "zoe_movie.h"
#include "zoe_draw.h"

#define READY 4u                                         /* pictures decoded ahead: 160 ms */
#define PICTURES 8u                                      /* ... and what the GPU may still be drawing: a place is used again 8 pictures later */
#define PLACE (512u * 448u * 4u)                         /* 384 lines; the drawing takes 256 from line 0 or 192 on */
#define REFS 3u                                          /* tools/movies.py */
#define ALIGN(x, a) (((x) + (a) - 1) & ~((a) - 1))

static const ZoeMovie *movie;
static SceUID mem = -1, full = -1, empty = -1, thread = -1;
static SceAvcdecCtrl dec;
static int library, decoder;
static uint8_t *unit, *pictures;                         /* a unit of the file; the pictures stay for the next movie */
static uint32_t first, put, take, last;                  /* pictures of all movies: this one's first, finished, given to the game, its last */
static volatile int quit, failed;
static struct { uint32_t n, max_us; uint64_t decode_us, wait_us; } t;

void *zoe_movie_at(uint32_t n) { return pictures ? pictures + n % PICTURES * PLACE : NULL; }

static void *block(SceUID *mem, const char *name, SceKernelMemBlockType type, uint32_t bytes)
{
    void *p = NULL;
    *mem = sceKernelAllocMemBlock(name, type, bytes, NULL);
    if (*mem < 0 || sceKernelGetMemBlockBase(*mem, &p) < 0) { LOG("movie: %s, %u KB: %08x\n", name, (unsigned)(bytes >> 10), (unsigned)*mem); return NULL; }
    return p;
}
static int room(void)                                    /* for the pictures, once */
{
    SceUID m;
    uint32_t bytes = ALIGN(PICTURES * PLACE, 0x40000u);
    if (pictures) return 1;
    uint8_t *p = block(&m, "zoe_movie_pic", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, bytes);
    if (!p) return 0;
    memset(p, 0, bytes);
    int r = sceGxmMapMemory(p, bytes, SCE_GXM_MEMORY_ATTRIB_READ);
    if (r < 0) LOG("movie: the GPU cannot read the pictures: %08x\n", (unsigned)r);
    pictures = p;
    return 1;
}

static int work(SceSize n, void *p)
{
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
        pic.frame.opt.rgba.alpha = 0xFF;           /* the GS's 80h */
        pic.frame.pPicture[0] = zoe_movie_at(put);
        int r = fread(unit, 1, movie->size[i], movie->f) == movie->size[i] ? sceAvcdecDecode(&dec, &au, &out) : -1;
        if (r >= 0 && !out.numOfOutput) {                /* it keeps some pictures back: later units bring them */
            sceKernelSignalSema(empty, 1);
            continue;
        }
        if (r < 0 || out.numOfOutput != 1) {
            LOG("movie: unit %u: %08x, %u pictures\n", (unsigned)i, (unsigned)r, (unsigned)out.numOfOutput);
            failed = 1;
            sceKernelSignalSema(full, 1);
            return 0;
        }
        a = sceKernelGetProcessTimeWide() - a;
        t.n++;
        t.decode_us += a;
        if (a > t.max_us) t.max_us = (uint32_t)a;
        last = put++;
        sceKernelSignalSema(full, 1);
    }
    for (uint32_t i = put - first; i && i < movie->n; i++) {     /* ... and the last ones (5) for good: the one before them again */
        sceKernelWaitSema(empty, 1, NULL);
        if (quit) return 0;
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
    quit = failed = 0;
    first = last = take = put = put + 1;                 /* one may have been half done */
    memset(&t, 0, sizeof t);
    memset(&dec, 0, sizeof dec);
    /* nothing to load first: the system has it in every program, SCE_SYSMODULE_AVCDEC is refused (805A1000) */
    if ((r = sceVideodecInitLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC, &init)) < 0) goto bad;
    library = 1;
    if ((r = sceAvcdecQueryDecoderMemSize(SCE_VIDEODEC_TYPE_HW_AVCDEC, &want, &need)) < 0) goto bad;
    dec.frameBuf.size = need.frameMemSize;
    r = -1;
    dec.frameBuf.pBuf = block(&mem, "zoe_movie_dec", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, ALIGN(need.frameMemSize, 0x100000u));
    unit = memalign(64, ALIGN(m->largest, 64u));
    if (!dec.frameBuf.pBuf || !unit || m->w != 512 || m->h != ZOE_MOVIE_ROWS * 16 || !room()) goto bad;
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
    uint32_t n = (int32_t)(last - take) < 0 ? last : take;
    zd_be_drain();                                       /* the game takes its uploads for done as soon as they are sent, and has only two
                                                          * buffers: core 1 found the next picture but one in the lower half */
    for (uint32_t k = 0; k < 512 / 16 * ZOE_MOVIE_ROWS; k++, to += 1024) memcpy(to, (uint32_t[4]){ZOE_MOVIE_STAMP, n, k, ~n}, 16);
    take++;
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
    if (mem >= 0) sceKernelFreeMemBlock(mem);
    mem = -1;
    free(unit);
    unit = NULL;
    thread = full = empty = -1;
    decoder = library = 0;
    if (t.n) LOG("movie: %u pictures decoded, on average %u us each, at most %u; the game waited %u us each\n",
                 (unsigned)t.n, (unsigned)(t.decode_us / t.n), (unsigned)t.max_us, (unsigned)(t.wait_us / t.n));
}
