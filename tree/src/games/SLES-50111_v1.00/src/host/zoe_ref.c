/* zoe_ref.c - pictures of the game from the reference renderer (hle/host/gs_ref.c).
 *
 * --shots FROM-TO/STEP:PREFIX: PREFIX<pass>.ppm every STEP main-loop passes. Pixels are only drawn from 8 passes before
 * a picture (GS memory outside the frame buffers is always kept right). --prims N: logs the first N primitives
 * of each picture's last pass. --vram PASS:FILE: the GS memory. */
#include <stdlib.h>
#include "hle.h"
#include "zoe.h"
#include "gs_ref.h"

static unsigned from, to, step, vram_at;
static int prims;
static const char *prefix, *vram_to;

int zoe_ref_arg(int argc, char **argv, int *i)
{
    const char *o = argv[*i];
    if (*i + 1 >= argc) return 0;
    if (!strcmp(o, "--shots")) {
        const char *p = strchr(argv[++*i], ':');
        if (!p || sscanf(argv[*i], "%u-%u/%u", &from, &to, &step) != 3 || !step) return 0;
        prefix = p + 1;
    } else if (!strcmp(o, "--prims")) {
        prims = atoi(argv[++*i]);
    } else if (!strcmp(o, "--vram")) {
        const char *p = strchr(argv[++*i], ':');
        if (!p) return 0;
        vram_at = (unsigned)atoi(argv[*i]);
        vram_to = p + 1;
    } else return 0;
    hle_gfx_dma = gsr_dma;
    gsr_draw = 0;
    return 1;
}

void zoe_ref_tick(void)
{
    if (!hle_gfx_dma) return;
    unsigned n = (unsigned)hle_mainloop_iters;
    if (prefix && n >= from && n <= to && (n - from) % step == 0) {
        char name[256];
        snprintf(name, sizeof name, "%s%05u.ppm", prefix, n);
        gsr_shot(name);
        gsr_stats();
    }
    if (vram_to && n == vram_at) gsr_vram(vram_to);
    unsigned left = n < from ? from - n : step - (n - from) % step;
    gsr_draw = prefix && n < to && left <= 8;
    gsr_log = left == 1 ? prims : 0;
}
