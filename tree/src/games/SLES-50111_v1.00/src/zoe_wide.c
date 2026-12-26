/* zoe_wide.c - a real 16:9 picture: more to see at the sides, instead of a 4:3 picture pulled wide.
 *
 * --wide 1: every camera of the game keeps its horizontal scale at +548; three quarters of it makes room for 16:9. The game's
 * sums from screen to world read the same field. 2D (HUD, text, the cockpit's lines) stays pulled wide. Where the scale sits comes
 * from PCSX2's widescreen patch (docs/zoe/CREDITS.md). */
#include <stdlib.h>
#include <string.h>
#include "hle.h"
#include "zoe.h"

static int wide;

int zoe_wide_arg(int argc, char **argv, int *i)
{
    if (strcmp(argv[*i], "--wide") || *i + 1 >= argc) return 0;
    wide = atoi(argv[++*i]);
    return 1;
}

/* the camera's constructor: a0 = camera. Its last steps once more with the new scale: projection, then the products */
void GUEST_FN(zoeCamera)(R5900Ctx *c);
void fn_00451380(R5900Ctx *c);
void fn_00451698(R5900Ctx *c);
HLE_FN(zoeCamera)
{
    uint32_t camera = (uint32_t)c->r[4].d[0];
    GUEST_FN(zoeCamera)(c);
    if (!wide) return;
    sw_(camera + 548, 0x3F400000u);
    c->r[4].d[0] = camera;
    fn_00451380(c);
    sw_(camera + 620, 0xFFFFFFFFu);
    c->r[4].d[0] = camera;
    fn_00451698(c);
    sw_(camera + 620, 0);
}
