/* zoe_movie.h - the pictures of the game's movies, from the converted files (tools/movies.py) */
#ifndef ZOE_MOVIE_H
#define ZOE_MOVIE_H
#include <stdint.h>
#include <stdio.h>

typedef struct {
    FILE *f;                                             /* at the first unit */
    uint32_t w, h, n, largest;
    uint32_t *size;                                      /* n bytes counts, one H.264 unit per picture */
} ZoeMovie;

int zoe_movie_arg(int argc, char **argv, int *i);        /* --movies DIR */
void zoe_movie_report(void);

/* the platform's decoder: host/zoe_movie_host.c, vita/zoe/zoe_movie_vita.c. One movie at a time, pictures in order */
int zoe_movie_dec_open(const ZoeMovie *m);               /* 0 = ready; the file stays the caller's, but only the decoder reads it now */
int zoe_movie_dec_picture(uint8_t *to);                  /* the next one: 0 = done. RGBA with alpha 80h, blocks of 16 x 16, column by column */
void zoe_movie_dec_close(void);

/* one row of 16 x 16 blocks from w x 16 pixels, to its place in every column */
void zoe_movie_blocks(uint8_t *to, const uint8_t *from, uint32_t pitch, uint32_t w, uint32_t h, uint32_t row);
#endif
