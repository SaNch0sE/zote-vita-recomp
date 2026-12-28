/* zoe_cut.c - ZOE.DAT without the PS2's movie pictures, as tools/cut.py makes it.
 *
 * 1.2 of its 1.9 GB are MPEG-2 pictures nobody decodes here: zoe_movie.c shows the same movies from files of their own. All it
 * wants of the old ones is the beginning, which tells which movie it is, and where each picture begins. The rest was cut out,
 * and the game reads zeros there. Every other byte is where the game expects it.
 *
 * The file: "ZOECUT1", 0, then the size it stands for, where its data begins, bytes of data, number of pairs; then the pairs, 16 bits
 * each: so many bytes that are there, so many that are not. A ZOE.DAT without that beginning is the disc's own and is read as it is.
 * All calls come under the disc's lock (hle_disc.c). */
#include <stdlib.h>
#include <string.h>
#include "hle.h"

#define PER 256u                                         /* pairs between two places to start looking from */

typedef struct { uint16_t there, gone; } Pair;
static struct { uint32_t full, data, kept, n; Pair *pair; struct { uint32_t at, kept; } *mark; } cut;
static int state;                                        /* 0 not looked at yet, 1 the disc's own, 2 cut, -1 broken */

static int look_at(int h)
{
    char magic[8];
    uint32_t v[4], at = 0, kept = 0;
    if (hle_plat_pread(h, 0, magic, 8) != 8) return -1;
    if (memcmp(magic, "ZOECUT1", 8)) return 1;
    if (hle_plat_pread(h, 8, v, 16) != 16 || !v[3] || v[3] > 4000000u || v[1] < 24 + 4 * v[3]) return -1;
    if (hle_plat_size(h) != (int64_t)v[1] + v[2]) return -1;
    cut.full = v[0]; cut.data = v[1]; cut.kept = v[2]; cut.n = v[3];
    cut.pair = malloc(cut.n * sizeof *cut.pair);
    cut.mark = malloc((cut.n / PER + 1) * sizeof *cut.mark);
    if (!cut.pair || !cut.mark || hle_plat_pread(h, 24, cut.pair, cut.n * 4) != (int64_t)cut.n * 4) return -1;
    for (uint32_t i = 0; i < cut.n; i++) {
        if (i % PER == 0) { cut.mark[i / PER].at = at; cut.mark[i / PER].kept = kept; }
        at += (uint32_t)cut.pair[i].there + cut.pair[i].gone;
        kept += cut.pair[i].there;
    }
    return at == cut.full && kept == cut.kept ? 2 : -1;
}

/* what lies together in the whole file lies together in this one: one read, into the end of `dst`, and then it is moved apart */
static int64_t read_cut(int h, uint32_t off, uint8_t *dst, uint32_t n)
{
    if (off >= cut.full) return 0;
    if (n > cut.full - off) n = cut.full - off;
    uint32_t lo = 0, hi = (cut.n - 1) / PER;
    while (lo < hi) {
        uint32_t mid = (lo + hi + 1) / 2;
        if (cut.mark[mid].at <= off) lo = mid; else hi = mid - 1;
    }
    uint32_t i = lo * PER, at = cut.mark[lo].at, from = cut.mark[lo].kept;
    while (off - at >= (uint32_t)cut.pair[i].there + cut.pair[i].gone) {
        at += (uint32_t)cut.pair[i].there + cut.pair[i].gone;
        from += cut.pair[i++].there;
    }
    const uint32_t in = off - at, first = i;             /* bytes of the first pair that lie before `off` */
    uint32_t have = 0, left = n;
    for (uint32_t skip = in; left; i++, skip = 0) {
        uint32_t t = cut.pair[i].there, g = cut.pair[i].gone;
        if (skip < t) t -= skip; else { g -= skip - t; t = 0; }
        if (t > left) t = left;
        have += t; left -= t;
        left -= g < left ? g : left;
    }
    from += in < cut.pair[first].there ? in : cut.pair[first].there;
    uint8_t *r = dst + (n - have), *w = dst;
    if (have && hle_plat_pread(h, (uint64_t)cut.data + from, r, have) != (int64_t)have) return -1;
    left = n; i = first;
    for (uint32_t skip = in; left; i++, skip = 0) {
        uint32_t t = cut.pair[i].there, g = cut.pair[i].gone;
        if (skip < t) t -= skip; else { g -= skip - t; t = 0; }
        if (t > left) t = left;
        if (w != r) memmove(w, r, t);
        w += t; r += t; left -= t;
        if (g > left) g = left;
        memset(w, 0, g);
        w += g; left -= g;
    }
    return n;
}

int64_t hle_pack_disc_pread(int h, const char *rel, uint64_t off, void *dst, uint32_t n)
{
    if (strcmp(rel, "ZOE.DAT")) return hle_plat_pread(h, off, dst, n);
    if (!state) state = look_at(h);
    return state == 1 ? hle_plat_pread(h, off, dst, n) : state == 2 ? read_cut(h, (uint32_t)off, dst, n) : -1;
}
