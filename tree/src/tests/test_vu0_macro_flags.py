"""The MAC and status flags of VU0 macro mode (vu/macro.py FLAG_PCS, runtime vu0_flags): VSUB / VMULA / VMSUB, then CFC2,
translated in both register forms and run on the host. The expected flags come from exact rationals."""
import os
import random
import subprocess

import pytest

from ps2rc.r5900 import decode
from ps2rc.vu import macro
from tests.test_vu0_macro_ext import ROOT, mul, sp1, sp2, sub, val, pack

CODE = [sp1(0x2C, 0xF, 2, 1, 5),                             # vsub.xyzw vf5, vf1, vf2
        sp2(0x2A, 0xF, 4, 3),                                # vmula.xyzw ACC, vf3, vf4
        sp1(0x2D, 0xD, 5, 1, 6),                             # vmsub.xyw vf6, vf1, vf5
        0x48428800, 0x48438000]                              # cfc2 r2, vi17; cfc2 r3, vi16


def flags(res):
    """res: {lane: bits}"""
    mac = 0
    for i, x in res.items():
        mac |= (x >> 31) << (7 - i) | (0 if x & 0x7F800000 else 1) << (3 - i)
    return mac, (1 if mac & 15 else 0) | (2 if mac & 0xF0 else 0)


def msub(acc, a, b):
    v = val(acc) - val(mul(a, b))
    return pack(v, 0x80000000 if v == 0 and acc >> 31 and not mul(a, b) >> 31 else 0)


def test_only_readers_are_flagged():
    insns = [decode(w, 0x1000 + 4 * i) for i, w in enumerate(CODE)]
    assert macro.flag_pcs(insns) == {0x1000, 0x1004, 0x1008}
    assert macro.flag_pcs(insns[:3]) == frozenset()


@pytest.mark.parametrize("local", [False, True])
def test_flags(tmp_path, monkeypatch, local):
    insns = [decode(w, 0x1000 + 4 * i) for i, w in enumerate(CODE)]
    monkeypatch.setattr(macro, "FLAG_PCS", macro.flag_pcs(insns))
    emit = macro.stmt_loc if local else macro.stmt
    body = [emit(i, None, lambda r: "c->r[%d].d[0]" % r, lambda r, v: "c->r[%d].d[0] = %s;" % (r, v), None) for i in insns]
    rnd, sp = random.Random(5), [0, 0x80000000, 0x3F800000, 0xBF800000, 0x40000000, 0x00400000, 0x7F7FFFFF, 0x44C30000]
    cases = [[rnd.choice(sp) if rnd.random() < .5 else (rnd.getrandbits(1) << 31 | rnd.randint(110, 140) << 23 |
                                                        rnd.getrandbits(23)) for _ in range(16)] for _ in range(1500)]
    names = [(r, i) for r in range(1, 7) for i in range(4)]
    loc = ("uint32_t " + ", ".join("v%d_%d = c->vu0.vf[%d].w[%d]" % (r, i, r, i) for r, i in names) +
           ", va_0 = 0, va_1 = 0, va_2 = 0, va_3 = 0;" if local else "")
    src = tmp_path / "t.c"
    src.write_text("""#include <stdio.h>
#include <fenv.h>
#include <string.h>
#include <xmmintrin.h>
#include "r5900_rt.h"
static const uint32_t in[][16] = {%s};
static R5900Ctx ctx;
__attribute__((noinline)) static void run(R5900Ctx *c) { %s
%s }
int main(void) {
    fesetround(FE_TOWARDZERO); _mm_setcsr(_mm_getcsr() | 0x8040);
    for (unsigned k = 0; k < sizeof in / sizeof *in; k++) {
        memset(&ctx, 0, sizeof ctx); memcpy(ctx.vu0.vf[1].w, in[k], 64); ctx.vu0.vi[16] = 0;
        run(&ctx); printf("%%x %%x\\n", (unsigned)ctx.r[2].d[0], (unsigned)ctx.r[3].d[0]);
    }
}""" % (",\n".join("{" + ",".join("0x%xu" % x for x in c) + "}" for c in cases), loc, "\n".join(body)))
    exe = tmp_path / "t"
    subprocess.run(["gcc", "-O2", "-w", "-frounding-math", "-ffp-contract=off", "-I" + os.path.join(ROOT, "runtime"), str(src),
                    "-o", str(exe), "-lm"], check=True)
    out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.split("\n")
    seen = set()
    for c, line in zip(cases, out):
        v1, v2, v3, v4 = c[:4], c[4:8], c[8:12], c[12:]
        v5 = [sub(a, b) for a, b in zip(v1, v2)]
        acc = [mul(a, b) for a, b in zip(v3, v4)]
        last = {i: msub(acc[i], v1[i], v5[i]) for i in (0, 1, 3)}
        mac, st = flags(last)
        sticky = st | flags(dict(enumerate(v5)))[1] | flags(dict(enumerate(acc)))[1]
        assert [int(x, 16) for x in line.split()] == [mac, st | sticky << 6], (c, line)
        seen.add(mac)
    assert len(seen) > 20
