/* zoe_movie.c - the game's movies: Sony's sceMpeg library without the PS2's video decoder.
 *
 * A .pss file holds MPEG-2 video, voices, subtitles and cutscene data. The game reads it, takes it apart, asks for one
 * picture at a time, and draws and paces it itself; all of that is still the game's code. Only "decode the next
 * picture" is ours: picture N comes from a file with the same video in H.264, which the Vita's hardware can decode. The MPEG-2
 * data is taken from the game's buffer as if it were decoded, picture by picture, because the voices sit between it.
 *
 * sceMpeg (PS2 library, 80 bytes): +0 width, +4 height, +8 pictures so far, +64 its own data: +0 "that was the last one",
 * +12 + 8 * type a callback and +16 + 8 * type its argument; callback(sceMpeg, record, argument). Type 1, "no data": hands
 * over more with sceMpegAddBs and returns 1, or returns 0 when there is nothing yet. Type 5, "time stamp": takes the entries up
 * to this picture out of a queue of 1024, which would be full after 40 s, and writes 16 bytes at record + 8. It finds "this
 * picture" by where the video chip reads: the address register of its DMA channel. */
#include <stdlib.h>
#include <string.h>
#include "hle.h"
#include "zoe_movie.h"

#define KEY_BYTES 16384u                                 /* what the file is named after */
#define IPU_READS_AT 0x1000B410u                         /* D4_MADR */
#define PHYS(a) ((a) & (HLE_RAM_SIZE - 1))

static const char *dir;
static ZoeMovie movie;
static int open_state;                                   /* 0 not tried yet, 1 decoding, -1 no picture */
static uint64_t key;
static uint32_t player;                                  /* the sceMpeg that asks for data */
static uint32_t bytes, headers, served, last4;           /* of the MPEG-2 stream: read, picture headers seen, pictures given out */
static uint32_t decoded;                                 /* ... and taken from the file */
static uint32_t begins[1024];                            /* guest addresses of the last picture headers */
static int ended;
static struct { uint32_t movies, pictures, missing; } stat;

static void close_movie(void)
{
    if (open_state > 0) zoe_movie_dec_close();
    if (movie.f) fclose(movie.f);
    free(movie.size);
    memset(&movie, 0, sizeof movie);
    open_state = 0;
}

static void forget(void)
{
    if (served) LOG("movie: closed after %u pictures\n", served);
    close_movie();
    key = 0xCBF29CE484222325ull;
    bytes = headers = served = decoded = ended = 0;
    last4 = 0xFFFFFFFFu;
}

static int open_movie(void)
{
    char path[512];
    uint32_t h[4];
    char magic[4];
    if (!dir) { LOG("movie: %016llx: no --movies folder, the picture stays black\n", (unsigned long long)key); return -1; }
    snprintf(path, sizeof path, "%s/%016llx.zmv", dir, (unsigned long long)key);
    movie.f = fopen(path, "rb");
    if (!movie.f) { LOG("movie: %016llx.zmv is not there, the picture stays black\n", (unsigned long long)key); return -1; }
    if (fread(magic, 1, 4, movie.f) != 4 || memcmp(magic, "ZMV1", 4) || fread(h, 4, 4, movie.f) != 4 || !h[2] || h[2] > 100000u || h[3] > 0x400000u) goto bad;
    movie.w = h[0]; movie.h = h[1]; movie.n = h[2]; movie.largest = h[3];
    if (movie.w > 512 || movie.h > 512 || (movie.w | movie.h) & 15 || !movie.w || !movie.h) goto bad;
    movie.size = malloc(4 * movie.n);
    if (!movie.size || fread(movie.size, 4, movie.n, movie.f) != movie.n) goto bad;
    for (uint32_t i = 0; i < movie.n; i++) if (movie.size[i] > movie.largest) goto bad;
    if (zoe_movie_dec_open(&movie)) goto bad;
    stat.movies++;
    LOG("movie: %016llx.zmv at pass %llu: %ux%u, %u pictures\n", (unsigned long long)key, (unsigned long long)hle_mainloop_iters, movie.w, movie.h, movie.n);
    return 1;
bad:
    LOG("movie: %016llx.zmv cannot be played\n", (unsigned long long)key);
    fclose(movie.f);
    free(movie.size);
    memset(&movie, 0, sizeof movie);
    return -1;
}

/* the data goes no further: all that counts is where pictures begin, and how the file is called */
static void look(const uint8_t *p, uint32_t n, uint32_t at)
{
    static uint8_t head[8];
    for (uint32_t i = 0; i < n; i++) {
        if (bytes < sizeof head) head[bytes] = p[i];
        if (bytes < KEY_BYTES) key = (key ^ p[i]) * 0x100000001B3ull;
        bytes++;
        last4 = last4 << 8 | p[i];
        if (last4 == 0x00000100u) begins[headers++ % 1024] = at + i;
        else if (last4 == 0x000001B7u) { ended = 1; break; }
        if (bytes == sizeof head && !memcmp(head, "\0\0\1\xB3", 4)) {
            sw_(player, (uint32_t)head[4] << 4 | head[5] >> 4);
            sw_(player + 4, (uint32_t)(head[5] & 15) << 8 | head[6]);
        }
    }
}

void GUEST_FN(sceMpegCreate)(R5900Ctx *c);
HLE_FN(sceMpegCreate) { forget(); GUEST_FN(sceMpegCreate)(c); }
HLE_FN(sceMpegDelete) { forget(); RET(1); }

/* (sceMpeg, data, bytes - 19) as the game calls it. The library does not read the first one, so translated code does not pass it */
HLE_FN(sceMpegAddBs)
{
    uint32_t n = (ARG(2) + 19) & ~15u;
    look(gptr(PHYS(ARG(1)), n), n, PHYS(ARG(1)));
    RET(1);
}

static uint32_t callback(R5900Ctx *c, uint32_t own, int type)
{
    uint32_t fn = gw(own + 12 + 8 * (uint32_t)type), sp = (uint32_t)c->r[29].d[0];
    if (!fn) return 0;
    c->r[29].d[0] = (uint64_t)(int64_t)(int32_t)(sp - 64);        /* the record: on the stack */
    uint32_t r = hle_call(c, fn, 3, player, sp - 48, gw(own + 16 + 8 * (uint32_t)type));
    c->r[29].d[0] = (uint64_t)(int64_t)(int32_t)sp;
    return r;
}

HLE_FN(sceMpegGetPicture)                                /* (sceMpeg, picture, blocks) */
{
    uint32_t mp = PHYS(ARG(0)), to = PHYS(ARG(1)), blocks = ARG(2), own = PHYS(gw(mp + 64));
    sw_(own, 0);
    player = mp;
    /* a picture is complete when the next one begins; with the last one the game wants to hear that it was the last */
    while (!ended && headers < served + 2)
        if (!callback(c, own, 1)) hle_wait_vsync();
    if (served < headers) hle_mem_write(c, IPU_READS_AT, 4, begins[served % 1024]);
    callback(c, own, 5);
    uint32_t n = blocks * 1024u;
    uint8_t *p = gptr(to, n);
    if (!open_state && (ended || bytes >= KEY_BYTES)) open_state = open_movie();
    if (!open_state)                                     /* which file is not known yet, and a movie that does not begin within 50 passes is
                                                          * given up (0x4397E0). Only one is that slow, and it begins with 2 s of this colour */
        for (uint32_t i = 0; i < n; i += 4) sw_(to + i, 0x80090909u);
    for (int two = 0; open_state > 0 && two < 2 && decoded <= served; two++, decoded++)      /* two at a time until it is level */
        if (movie.w * movie.h * 4 != n || served >= movie.n || zoe_movie_dec_picture(p)) {
            LOG("movie: no picture %u\n", served);
            close_movie();
            open_state = -1;
        }
    if (open_state < 0) {
        stat.missing++;
        for (uint32_t i = 0; i < n; i += 4) sw_(to + i, 0x80000000u);
    }
    stat.pictures++;
    served++;
    sw_(mp + 8, served);
    if (ended && served >= headers) sw_(own, 1);
    RET(1);
}

void zoe_movie_blocks(uint8_t *to, const uint8_t *from, uint32_t pitch, uint32_t w, uint32_t h, uint32_t row)
{
    for (uint32_t y = 0; y < 16; y++)
        for (uint32_t x = 0; x < w / 16; x++)
            memcpy(to + (x * (h / 16) + row) * 1024 + y * 64, from + y * pitch + x * 64, 64);
}

int zoe_movie_arg(int argc, char **argv, int *i)
{
    if (strcmp(argv[*i], "--movies") || *i + 1 >= argc) return 0;
    dir = argv[++*i];
    return 1;
}

void zoe_movie_report(void)
{
    if (stat.pictures) LOG("movies: %u opened, %u pictures, %u of them black\n", stat.movies, stat.pictures, stat.missing);
}
