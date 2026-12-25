/* zoe_vu0.c - VCALLMS: the game's VU0 program, translated from the player's copy (pack.toml [[convert.generators]]).
 *
 * The program is uploaded once, at the start, and stays at VU0 0x800. It keeps a stack of matrices in VU0 data memory
 * (VI14 is the stack pointer), so what one call leaves there the next ones use. */
#include "hle.h"

int zoe_vu0(R5900Ctx *c, uint32_t addr);

void hle_pack_vcallms(R5900Ctx *c, uint32_t pc, uint32_t addr)
{
    HLE_FID_SCOPE(3);
    hle_stat_vcallms_hle++;
    if (zoe_vu0(c, addr)) hle_die(c, "VCALLMS at %08x: %04x is not an entry of the VU0 program", pc, addr);
}
