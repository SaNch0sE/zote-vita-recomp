/* zoe_movie_host.c - the movies on the PC, for tests: an ffmpeg program decodes them (ZOE_FFMPEG, or the one in the path) */
#include <stdlib.h>
#include "hle.h"
#include "zoe_movie.h"

static FILE *pipe_;
static uint8_t *px;
static uint32_t w, h;

int zoe_movie_dec_open(const ZoeMovie *m)
{
    char cmd[1200], tmp[] = "/tmp/zoe_movie_XXXXXX";
    const char *ff = getenv("ZOE_FFMPEG");
    int fd = mkstemp(tmp);
    FILE *o = fd < 0 ? NULL : fdopen(fd, "wb");
    uint8_t *b = malloc(m->largest);
    if (!o || !b) return -1;
    for (uint32_t i = 0; i < m->n; i++) if (fread(b, 1, m->size[i], m->f) != m->size[i] || fwrite(b, 1, m->size[i], o) != m->size[i]) return -1;
    fclose(o);
    free(b);
    snprintf(cmd, sizeof cmd, "'%s' -v error -threads 2 -f h264 -i %s -f rawvideo -pix_fmt rgba - ; rm %s", ff ? ff : "ffmpeg", tmp, tmp);
    w = m->w; h = m->h;
    px = malloc(w * 4 * 16);
    pipe_ = popen(cmd, "r");
    return pipe_ && px ? 0 : -1;
}

int zoe_movie_dec_picture(uint8_t *to)
{
    for (uint32_t row = 0; row < h / 16; row++) {
        if (fread(px, w * 4, 16, pipe_) != 16) return -1;
        for (uint32_t i = 3; i < w * 4 * 16; i += 4) px[i] = 0x80;
        zoe_movie_blocks(to, px, w * 4, w, h, row);
    }
    return 0;
}

void zoe_movie_dec_close(void)
{
    if (pipe_) pclose(pipe_);
    free(px);
    pipe_ = NULL; px = NULL;
}
