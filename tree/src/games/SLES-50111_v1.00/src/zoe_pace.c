/* zoe_pace.c - a game that is late draws less often, it does not run slower.
 *
 * Once a pass the game looks how many VBlanks have gone by without it. If there were any it leaves pictures out, does not wait, and so catches up:
 * on the PS2 a heavy scene has fewer pictures, never slow motion. Here a VBlank comes when the game has nothing left to do, however long that took,
 * so it never saw one go by. Now it does, when it is late by two or more: up to that, faster passes make it up and no picture is lost.
 * --skip 0: as before; --late N: every Nth pass is told it is late (tests on the PC, the same every time). */
#include <stdlib.h>
#include <string.h>
#include "hle.h"
#include "zoe.h"

void GUEST_FN(zoePacing)(R5900Ctx *c);

#define FRAME_US 20000
static int skip = 1, every;
static unsigned told;

int zoe_pace_arg(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) return 0;
    if (!strcmp(argv[*i], "--skip")) { skip = atoi(argv[++*i]); return 1; }
    if (!strcmp(argv[*i], "--late")) { every = atoi(argv[++*i]); return 1; }
    return 0;
}

unsigned zoe_pace_told(void) { return told; }

HLE_FN(zoePacing)
{
    int64_t late = hle_plat_late_us ? hle_plat_late_us() : 0;     /* 0 too where time is not real, and after a stop so long that the clock starts anew */
    if (skip && (late >= 2 * FRAME_US || (every && hle_mainloop_iters % (unsigned)every == 0))) {
        told++;
        hle_safe_point(c, EE_HZ / 50);
    }
    GUEST_FN(zoePacing)(c);
}
