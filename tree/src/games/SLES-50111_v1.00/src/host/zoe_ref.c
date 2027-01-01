/* zoe_ref.c - pictures of the game from the reference renderer (hle/host/gs_ref.c).
 *
 * --shots FROM-TO/STEP:PREFIX: PREFIX<pass>.ppm every STEP main-loop passes. Pixels are only drawn from 8 passes before
 * a picture (GS memory outside the frame buffers is always kept right). --prims N: logs the first N primitives
 * of each picture's last pass. --census 1: the states drawn with since the last picture. --vram PASS:FILE: the GS memory.
 * --draw 1: the same by zoe_draw.c, what the Vita draws with.
 * --vif PASS:FILE: what is sent to VIF1 in the two passes after that one. */
#include <stdlib.h>
#include "hle.h"
#include "zoe.h"
#include "gs_ref.h"
#include "zoe_draw.h"

static unsigned from, to, step, vram_at;
static int prims, use_draw;
static uint32_t new_over = ~0u;
extern int zd_check;                                     /* zoe_draw_host.c */
void zd_check_report(void);
static unsigned vif_at;
static const char *prefix, *vram_to, *vif_to;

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
    } else if (!strcmp(o, "--census")) {
        gsr_census = atoi(argv[++*i]);
    } else if (!strcmp(o, "--shiny")) {
        zd_no_shiny = !atoi(argv[++*i]);
    } else if (!strcmp(o, "--models")) {                 /* 0: every list decoded each time */
        zd_no_models = !atoi(argv[++*i]);
    } else if (!strcmp(o, "--prepare")) {                /* models written down ahead, up to so many batches a frame; 0: none */
        zd_prepare_here = atoi(argv[++*i]);
        zd_prepare_on = zd_prepare_here != 0;
    } else if (!strcmp(o, "--new")) {                    /* a line for each pass in which more batches than that were written down */
        new_over = (uint32_t)atoi(argv[++*i]);
    } else if (!strcmp(o, "--draw")) {                   /* pictures by zoe_draw.c instead */
        use_draw = atoi(argv[++*i]);
        zd_check = use_draw == 2;
    } else if (!strcmp(o, "--vif")) {
        const char *p = strchr(argv[++*i], ':');
        if (!p) return 0;
        vif_at = (unsigned)atoi(argv[*i]);
        vif_to = p + 1;
    } else if (!strcmp(o, "--vram")) {
        const char *p = strchr(argv[++*i], ':');
        if (!p) return 0;
        vram_at = (unsigned)atoi(argv[*i]);
        vram_to = p + 1;
    } else return 0;
    hle_gfx_dma = use_draw ? zd_kick : gsr_dma;
    if (zd_prepare_on && !zd_prepare_here) zd_prepare_here = 40;       /* about what the Vita has time for */
    gsr_draw = 0;
    return 1;
}

void zoe_ref_tick(void)
{
    if (!hle_gfx_dma) return;
    unsigned n = (unsigned)hle_mainloop_iters;
    static uint32_t new_was;
    if (zd_stats.new_batches - new_was > new_over && zd_stats.new_batches > new_was) LOG("NEW %u batches %u prepared %u used %u not as supposed %u\n", n, zd_stats.new_batches - new_was, zd_stats.prepared_batches, zd_stats.used, zd_stats.misfit);
    new_was = zd_stats.new_batches;
    if (prefix && n >= from && n <= to && (n - from) % step == 0) {
        char name[256];
        snprintf(name, sizeof name, "%s%05u.ppm", prefix, n);
        gsr_shot(name);
        gsr_stats();
        if (use_draw) {
            LOG("zoe_draw: batches %u, vertices %u, triangles %u, unknown %u\n", zd_stats.batches, zd_stats.verts, zd_stats.tris, zd_stats.unknown);
            zd_check_report();
            LOG("zoe_draw: models drawn %u in %u groups, recorded %u (%u with a changing texture), refused %u, moved %u, all forgotten %u times; sprites past the batches %u\n", zd_stats.models, zd_stats.groups, zd_stats.recorded, zd_stats.moving, zd_stats.refused, zd_stats.moved, zd_stats.forgot, zd_stats.sprites);
            LOG("zoe_draw: models prepared %u in %u batches, used %u, not as supposed %u; batches written down when drawn %u\n", zd_stats.prepared, zd_stats.prepared_batches, zd_stats.used, zd_stats.misfit, zd_stats.new_batches);
            LOG("zoe_draw: uploads %u KB, blocks changed %u\n", zd_stats.upload_bytes >> 10, zd_stats.blocks);
            memset(&zd_stats, 0, sizeof zd_stats);
            new_was = 0;
        }
    }
    if (vram_to && n == vram_at) gsr_vram(vram_to);
    if (gsr_vif) { fclose(gsr_vif); gsr_vif = NULL; }
    if (vif_to && n >= vif_at && n < vif_at + 2) gsr_vif = fopen(vif_to, n == vif_at ? "w" : "a");
    if (!step) return;
    unsigned left = n < from ? from - n : step - (n - from) % step;
    gsr_draw = prefix && n < to && left <= 8;
    gsr_log = left == 1 ? prims : 0;
}
