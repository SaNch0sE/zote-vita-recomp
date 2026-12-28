/* zoe_stage.c - the stage programs (stage/<x>/<x>.bin of ZOE.DAT).
 *
 * Each stage brings a small program, loaded to the heap, that tells the engine which object types the stage uses:
 * straight-line code, one call to clear the list and one call per type with (name hash, constructor), all constants. The
 * constructors are in the main program. Nothing of it needs translating: the few instructions such code is made of are
 * carried out here, and any other instruction stops the run. */
#include <stdlib.h>
#include <string.h>
#include "hle.h"
#include "zoe.h"

extern int rc_overlay_uncached;                          /* hle_main.c */
static uint32_t stage_pc;
static uint32_t stage_calls, stage_runs;

/* --stage OFFSET, a test aid: the script of `init` still holds the makers' list of stages, routines that set the state of the story, the
 * weapons and the stage. The one at OFFSET (hex) in init.scx is called instead of the start of a new game: docs/zoe/05-runtime.md.
 * --story N: that routine sets the state of the story to N instead of its own number, for another version of the same place. */
static uint32_t stage_first, stage_story;
/* --script PASS:OFFSET[,PASS:OFFSET], a test aid too: the routine at OFFSET (hex) of the stage's script runs at the start of that pass, as
 * when the game calls it: what follows a won fight without winning it. 0x43C958 runs a routine. */
static struct { uint64_t pass; uint32_t at; } script_run[4];
static int script_n, script_i;
/* --loop FROM-TO, a test aid: the passes FROM to TO over and over, so that a building falls for as long as it is to be measured. At this place the main
 * thread always stands at the same spot of its loop, so its registers and the memory (with the scratchpad, which lies in it) are all that has to be put
 * back; the buttons of --pad come again, too. What the kernel, the sound and the drawing keep goes on: it is a test, not a saved game. */
static uint64_t loop_from, loop_to, loop_time;
static uint8_t *loop_mem;
static R5900Ctx loop_ctx;
void zd_be_drain(void) __attribute__((weak));
static void loop(R5900Ctx *c)
{
    if (!loop_to || hle_mainloop_iters < loop_from) return;
    if (!loop_mem) {
        loop_mem = hle_plat_prof_alloc(HLE_RAM_SIZE);
        if (!loop_mem) { LOG("--loop: no memory\n"); loop_to = 0; return; }
        if (zd_be_drain) zd_be_drain();
        memcpy(loop_mem, hle_ram, HLE_RAM_SIZE);
        loop_ctx = *c; loop_time = hle_vtime;
    } else if ((hle_mainloop_iters - loop_from) % (loop_to - loop_from) == 0) {
        if (zd_be_drain) zd_be_drain();
        memcpy(hle_ram, loop_mem, HLE_RAM_SIZE);
        *c = loop_ctx;
        hle_pad_shift = hle_vtime - loop_time;
        LOG("LOOP %llu\n", (unsigned long long)hle_mainloop_iters);
    }
}
void hle_pack_loop_start(R5900Ctx *c)
{
    loop(c);
    if (script_i >= script_n || hle_mainloop_iters < script_run[script_i].pass) return;
    R5900Ctx was = *c;
    LOG("--script: routine %x at pass %llu\n", script_run[script_i].at, (unsigned long long)hle_mainloop_iters);
    c->r[4].d[0] = script_run[script_i++].at;
    rc_dispatch(c, 0x0043C958u);
    memcpy(c->r, was.r, sizeof was.r);
    memcpy(c->fpr, was.fpr, sizeof was.fpr);
    c->hi = was.hi; c->lo = was.lo;
}
int zoe_stage_arg(int argc, char **argv, int *i)
{
    if (!strcmp(argv[*i], "--loop") && *i + 1 < argc) {
        unsigned a = 0, b = 0;
        if (sscanf(argv[++*i], "%u-%u", &a, &b) != 2 || b <= a) return 0;
        loop_from = a; loop_to = b;
        return 1;
    }
    if (!strcmp(argv[*i], "--script") && *i + 1 < argc) {
        for (char *s = argv[++*i]; *s && script_n < 4; script_n++) {
            script_run[script_n].pass = strtoull(s, &s, 10);
            if (*s++ != ':') return 0;
            script_run[script_n].at = (uint32_t)strtoul(s, &s, 16);
            if (*s == ',') s++;
        }
        return 1;
    }
    if (!strcmp(argv[*i], "--story") && *i + 1 < argc) { stage_story = (uint32_t)strtoul(argv[++*i], NULL, 10); return 1; }
    if (strcmp(argv[*i], "--stage") || *i + 1 >= argc) return 0;
    stage_first = (uint32_t)strtoul(argv[++*i], NULL, 16);
    return 1;
}
static void stage_choose(void)
{
    static const uint8_t START[13] = {0xA7, 0xE8, 0x41, 0xB1, 0xFD, 0xFF, 0xA7, 0xE1, 0xE7, 0x20, 0, 0, 0xAA};       /* call, call 20e7, go on */
    uint8_t b[16];
    uint32_t to = stage_first;
    for (uint32_t a = HLE_BSS_END; a + 16 < hle_ram_end; a++) {
        if ((gw(a) & 0xFFFF) != 0xE8A7) continue;
        gcopy_in(b, a, 13);
        if (memcmp(b, START, 13)) continue;
        memcpy(b + 8, &to, 4); b[12] = 0xAA; b[13] = 0xA9;      /* call it, then return */
        gcopy_out(a, b, 14);
        LOG("--stage %x: the init script at %08x changed\n", to, a);
        if (stage_story) {                                       /* START is the script's first byte; the routine begins with: push N, drop, call 0x200CE0 */
            gcopy_in(b, a + to, 8);
            if (b[0] == 0xA0 && b[1] == 0xE0 && b[2] == 0xF1 && b[7] == 0xA3) gcopy_out(a + to + 3, &stage_story, 4);
            else LOG("--story: the routine at %x does not begin with the state of the story\n", to);
        }
        stage_first = 0;
    }
}

static void stage_run(R5900Ctx *c)
{
    uint32_t pc = stage_pc, target = 0;                  /* target: the call or return whose delay slot is next */
    uint32_t ra = (uint32_t)c->r[31].d[0];
    LOG("stage program at %08x\n", pc);
    stage_runs++;
    for (int guard = 0; guard < 0x4000; guard++, pc += 4) {
        uint32_t w = gw(pc), rs = w >> 21 & 31, rt = w >> 16 & 31, jump = target;
        uint64_t imm = (uint64_t)(int64_t)(int16_t)w, v;
        target = 0;
        if (w == 0) {
        } else if (w >> 26 == 0x0F && rs == 0) {                                  /* lui */
            c->r[rt].d[0] = (uint64_t)(int64_t)(int32_t)(w << 16);
        } else if (w >> 26 == 0x09) {                                             /* addiu */
            v = (uint64_t)(int64_t)(int32_t)((uint32_t)c->r[rs].d[0] + (uint32_t)imm);
            if (rt) c->r[rt].d[0] = v;
        } else if (w >> 26 == 0x0D) {                                             /* ori */
            if (rt) c->r[rt].d[0] = c->r[rs].d[0] | (w & 0xFFFFu);
        } else if (w >> 26 == 0x37 && rs == 29) {                                 /* ld from the stack */
            gcopy_in(&c->r[rt].d[0], (uint32_t)(c->r[29].d[0] + imm), 8);
        } else if (w >> 26 == 0x3F && rs == 29) {                                 /* sd to the stack */
            gcopy_out((uint32_t)(c->r[29].d[0] + imm), &c->r[rt].d[0], 8);
        } else if (!jump && (w >> 26 == 0x03 || w >> 26 == 0x02)) {               /* jal, j (a tail call) */
            target = (pc & 0xF0000000u) | (w & 0x03FFFFFFu) << 2;
            if (w >> 26 == 0x03) c->r[31].d[0] = pc + 8;
        } else if (!jump && w == 0x03E00008u) {                                   /* jr ra */
            target = 1;
        } else
            hle_die(c, "stage program: instruction %08x at %08x", w, pc);
        if (!jump) continue;
        if (jump == 1) { if (stage_first) stage_choose(); return; }
        int tail = gw(pc - 4) >> 26 == 0x02;
        if (jump >= HLE_BSS_END) hle_die(c, "stage program: call to %08x at %08x", jump, pc - 4);
        stage_calls++;
        rc_dispatch(c, jump);
        if (tail) { if (stage_first) stage_choose(); return; }
    }
    hle_die(c, "stage program: no end (return address %08x)", ra);
}

static rc_fn stage_lookup(uint32_t a)
{
    stage_pc = a;
    return stage_run;
}

/* every address above the program is the heap: code there is a stage program */
void hle_pack_boot_init(void)
{
    rc_overlay_lookup[1] = stage_lookup;
    rc_overlay_uncached = 1;                             /* one function for all addresses: with the cache, a stage loaded where it was
                                                          * before ran the program of the stage in between */
    rc_overlay_current = 1;
    rc_overlay_lo = HLE_BSS_END;
    rc_overlay_hi = hle_ram_end;
}

void hle_pack_report(void)
{
    LOG("stage programs: %u runs, %u calls\n", stage_runs, stage_calls);
    zoe_actor_report();
}
