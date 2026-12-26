/* zoe_vu0.c - VCALLMS: the game's VU0 program, translated from the player's copy (pack.toml [[convert.generators]]).
 *
 * The program is uploaded once, at the start, and stays at VU0 0x800. It keeps a stack of matrices in VU0 data memory
 * (VI14 is the stack pointer), so what one call leaves there the next ones use. */
#include "hle.h"

int zoe_vu0(R5900Ctx *c, uint32_t addr);

/* Translated code calls the program's routines directly (lever vcd: translate.py --vcd zoe_vu0:ADDRESSES) after the first
 * call has come this way. --vu0-hook leaves all calls here: --sample then counts them as the VU0 program. */
int rc_vu0d_ok, zoe_vu0_hook_only;

void rc_vu0d_call(R5900Ctx *c, uint32_t pc, uint32_t addr)
{
    rt_vu0_callms(c, pc, addr);
    if (!zoe_vu0_hook_only) rc_vu0d_ok = 1;
}

void hle_pack_vcallms(R5900Ctx *c, uint32_t pc, uint32_t addr)
{
    HLE_FID_SCOPE(3);
    hle_stat_vcallms_hle++;
    if (zoe_vu0(c, addr)) hle_die(c, "VCALLMS at %08x: %04x is not an entry of the VU0 program", pc, addr);
}
