/* vu0d_gen.c - lever vcd: the VU0 micro program #0 as entry functions the generated EE code calls
 * directly (ps2rc.vu.micro_gen --sym vu0d --extern --mode memory: the same translator and mode as the HLE's copy
 * vu0_prog0_gen.c, only the names and the linkage differ) + the glue of backend lever vcd (vu/macro.py VCD).
 * v2: fidst ids for the entries (see below).
 * Made on the user's machine from the user's own copy; never distributed. */
#include <string.h>
#include "r5900_rt.h"
/* the micro code keeps the C clamp (lever cv's asm costs it vmov transfers): equal to vu0_clamp for all inputs */
static inline __attribute__((always_inline)) uint32_t vu0d_clamp_c(uint32_t x)
{
    int32_t m = (int32_t)(x & 0x7FFFFFFFu);
    m = m < (int32_t)F_FMAX ? m : (int32_t)F_FMAX;
    m = (m >> 23) == 0 ? 0 : m;
    return (x & 0x80000000u) | (uint32_t)m;
}
#define vu0_clamp vu0d_clamp_c
/* v2 (2026-12-04): lever fidst for the micro code - the entries are compiled as vu0d_eNNN__body and the
   wrappers below put the entry's id into g_cur_fn while it runs: 0xF00A0000 | entry address in micro memory
   (e074 -> 0xF00A03A0). Range 0xF00A0000..0xF00A3FFF: apart from the HLE hooks (>= 0xF0100000, bind.py --fidst) and
   the HLE's own small ids. Same code and results as v1 (../vu0d_gen.c), plus the id. */
#define vu0d_e004 vu0d_e004__body
#define vu0d_e00d vu0d_e00d__body
#define vu0d_e074 vu0d_e074__body
#include "vu0d_micro.inc"
#undef vu0d_e004
#undef vu0d_e00d
#undef vu0d_e074
#undef vu0_clamp
volatile uint32_t g_cur_fn __attribute__((weak));       /* the generated units' weak definition (backend_c FIDST) */
#define VU0D_FID(e, addr)     void vu0d_##e(R5900Ctx *c) { uint32_t p_ = g_cur_fn; g_cur_fn = 0xF00A0000u | (addr); vu0d_##e##__body(c); g_cur_fn = p_; }
VU0D_FID(e004, 0x020u)
VU0D_FID(e00d, 0x068u)
VU0D_FID(e074, 0x3A0u)

void rt_vu0_callms(R5900Ctx *c, uint32_t pc, uint32_t addr);

/* 0 = no VCALLMS yet; 1 = the microcode uploaded at 0x5A2910 is program #0 (direct calls); -1 = it is not (every
   call through the HLE, which refuses it as before) */
int rc_vu0d_ok;

void rc_vu0d_call(R5900Ctx *c, uint32_t pc, uint32_t addr)
{
    if (rc_vu0d_ok == 0)        /* the first VCALLMS: the same check the HLE makes on its first call */
        rc_vu0d_ok = vu0d_is_code(c->ram + 0x005A2910u, 1960u) ? 1 : -1;
    rt_vu0_callms(c, pc, addr); /* this one call through the HLE as before (its check, milestone, statistics) */
}
