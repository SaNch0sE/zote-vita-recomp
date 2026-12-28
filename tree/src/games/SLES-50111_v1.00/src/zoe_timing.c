/* zoe_timing.c - what one pass of the main loop costs, and a check that two builds compute the same.
 *
 * --timing N: every N passes a log line with the real time per pass (median, 95 %, maximum, average) and hashes of the
 * guest's memory: the program's data, and the heap. Unpaced, a pass is only work: waiting for the VBlank costs virtual
 * time. Runs of the same input are identical, so equal hashes at the same pass mean equal results - between the PC and
 * the Vita, or between two translations. --dump PASS:FILE writes the guest RAM at the end of that pass. */
#include <stdlib.h>
#include <string.h>
#include "hle.h"
#include "zoe.h"
#include "zoe_sound.h"
#include "zoe_movie.h"

#define MAX_WINDOW 1000
extern int zoe_vu0_hook_only;                           /* zoe_vu0.c */
static unsigned window, n;
static float ms[MAX_WINDOW];
static double last = -1;
static uint64_t vu0_before, dump_at;
static const char *dump_to;

int hle_pack_host_arg(int argc, char **argv, int *i)
{
    if (zoe_ref_arg && zoe_ref_arg(argc, argv, i)) return 1;
    if (!strcmp(argv[*i], "--vu0-hook")) { zoe_vu0_hook_only = 1; return 1; }
    if (zoe_snd_arg(argc, argv, i) || zoe_movie_arg(argc, argv, i) || zoe_pace_arg(argc, argv, i) || zoe_parts_arg(argc, argv, i) || zoe_wide_arg(argc, argv, i) || zoe_stage_arg(argc, argv, i) || zoe_robot_arg(argc, argv, i)) return 1;
    if (!strcmp(argv[*i], "--date") && *i + 1 < argc) { hle_real_clock = atoi(argv[++*i]); return 1; }      /* 1: the console's date */
    if (!strcmp(argv[*i], "--timing") && *i + 1 < argc) {
        window = (unsigned)atoi(argv[++*i]);
        if (window > MAX_WINDOW) window = MAX_WINDOW;
        return 1;
    }
    if (!strcmp(argv[*i], "--dump") && *i + 1 < argc) {
        char *end;
        dump_at = strtoull(argv[++*i], &end, 10);
        dump_to = *end == ':' ? end + 1 : NULL;
        return dump_to != NULL;
    }
    return 0;
}

static uint32_t hash(uint32_t from, uint32_t to)
{
    uint32_t h = 2166136261u;
    for (uint32_t a = from & ~3u; a < to; a += 4) h = (h ^ *(const uint32_t *)(hle_ram + a)) * 16777619u, h ^= h >> 15;
    return h;
}

static int by_value(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

void hle_pack_frame_tick(void)
{
    if (zoe_ref_tick) zoe_ref_tick();
    zoe_robot_tick();
    if (dump_to && hle_mainloop_iters == dump_at) {
        FILE *f = fopen(dump_to, "wb");
        if (f) { fwrite(hle_ram, 1, HLE_RAM_SIZE, f); fclose(f); }
        last = -1;
    }
    if (!window) return;
    double now = hle_host_seconds();
    if (last >= 0) ms[n++] = (float)((now - last) * 1000.0);
    if (n == window) {
        double sum = 0;
        for (unsigned i = 0; i < n; i++) sum += ms[i];
        qsort(ms, n, sizeof ms[0], by_value);
        int actors = 0;
        for (int level = 0; level < 9; level++)
            for (uint32_t a = gw(HLE_SYM_actor_lists + 12 * level + 4); a && actors < 999; a = gw(a + 8)) actors++;
        LOG("TIMING pass %llu vtime %.2f: median %.2f p95 %.2f max %.2f avg %.2f ms, vu0 %u/pass, actors %d, late %u\n",
            (unsigned long long)hle_mainloop_iters, (double)hle_vtime / EE_HZ, ms[n / 2], ms[n * 95 / 100], ms[n - 1],
            sum / n, (unsigned)((hle_stat_vcallms_hle - vu0_before) / n), actors, zoe_pace_told());
        LOG("STATE pass %llu vtime %llu data %08x heap %08x\n", (unsigned long long)hle_mainloop_iters,
            (unsigned long long)hle_vtime, hash(HLE_CODE_HI, HLE_BSS_END), hash(HLE_BSS_END, 0x01F00000u));
        hle_plat_log_flush();
        n = 0;
        vu0_before = hle_stat_vcallms_hle;
        now = hle_host_seconds();
    }
    last = now;
}
