"""The VU0 macro instructions beyond the FMAC family (vu/macro.py _ext) and PSRAW, on the host.

Each instruction word is decoded and translated in both register forms (context and C locals), compiled with the runtime
header and run in round-toward-zero + flush-to-zero over random and edge-case operands. The expected bits come from
exact rationals here, not from the C runtime."""
import os
import random
import struct
import subprocess
from fractions import Fraction as Fr
from math import isqrt

import pytest

from ps2rc.r5900 import decode
from ps2rc.vu import macro

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FMAX = 0x7F7FFFFF
SIGN = 0x80000000


def sp1(fn, dest, ft, fs, fd):
    return 0x4A000000 | dest << 21 | ft << 16 | fs << 11 | fd << 6 | fn


def sp2(op, dest, ft, fs):                                  # op = 7-bit special-2 number
    return 0x4A000000 | dest << 21 | ft << 16 | fs << 11 | (op >> 2) << 6 | 0x3C | (op & 3)


# ---- reference model
def clamp(x):
    e = x >> 23 & 255
    return x & SIGN if e == 0 else (x & SIGN) | FMAX if e == 255 else x


def val(x):
    x = clamp(x)
    m = x & 0x7FFFFFFF
    v = Fr((m & 0x7FFFFF) | 0x800000) * Fr(2) ** ((m >> 23) - 150) if m else Fr(0)
    return -v if x & SIGN else v


def pack(v, zero_sign=0):
    """Toward zero, flush to zero, saturating."""
    if v == 0:
        return zero_sign
    s, v, e = (SIGN if v < 0 else 0), abs(v), 0
    e = v.numerator.bit_length() - v.denominator.bit_length()
    while Fr(2) ** e > v:
        e -= 1
    while Fr(2) ** (e + 1) <= v:
        e += 1
    if e > 127:
        return s | FMAX
    if e < -126:
        return s
    return s | (e + 127) << 23 | (int(v / Fr(2) ** (e - 23)) & 0x7FFFFF)


def mul(a, b):
    return pack(val(a) * val(b), (a ^ b) & SIGN)


def sub(a, b):
    a, b = clamp(a), clamp(b)
    v = val(a) - val(b)
    return pack(v, SIGN if v == 0 and a == SIGN and b == 0 else 0)


def div(s, t):
    return (s ^ t) & SIGN | FMAX if val(t) == 0 else pack(val(s) / val(t), (s ^ t) & SIGN)


def sqrt(t):
    v = abs(val(t))
    if v == 0:
        return 0
    k = 200                                                 # floor(sqrt(v) * 2^k), exact enough: v has 24 bits
    return pack(Fr(isqrt(v.numerator * 4 ** k // v.denominator), 2 ** k))


def rsqrt(s, t):
    if val(t) == 0:
        return (s ^ t) & SIGN | (FMAX if val(s) else 0)
    return pack(val(s) / val(sqrt(t)), s & SIGN)


def ftoi(n):
    return lambda x: max(-2 ** 31, min(2 ** 31 - 1, int(val(x) * 2 ** n))) & 0xFFFFFFFF


def itof(n):
    return lambda x: pack(Fr(x - (x >> 31 << 32)) / 2 ** n)


def order(x):
    return -(x & 0x7FFFFFFF) - 1 if x & SIGN else x


def vmax(a, b): return max(a, b, key=order)
def vmin(a, b): return min(a, b, key=order)


def opmula(a, s, t): return [mul(s[1], t[2]), mul(s[2], t[0]), mul(s[0], t[1]), a[3]]


def opmsub(a, s, t, d):
    p = opmula(a, s, t)
    return [sub(a[i], p[i]) for i in range(3)] + [d[3]]


# name, word, expected(regs) -> {register: lanes}; VF1 = s, VF2 = t, VF3 = d, ACC = "a", Q = "q"
L4 = range(4)
CASES = [("vopmula", sp2(0x2E, 14, 2, 1), lambda r: {"a": opmula(r["a"], r[1], r[2])}),
         ("vopmsub", sp1(0x2E, 14, 2, 1, 3), lambda r: {3: opmsub(r["a"], r[1], r[2], r[3])}),
         ("vopmsub", sp1(0x2E, 14, 2, 1, 1), lambda r: {1: opmsub(r["a"], r[1], r[2], r[1])}),
         ("vmaxx", sp1(0x10, 15, 2, 1, 3), lambda r: {3: [vmax(r[1][i], r[2][0]) for i in L4]}),
         ("vminiw", sp1(0x17, 15, 2, 1, 2), lambda r: {2: [vmin(r[1][i], r[2][3]) for i in L4]}),
         ("vmax", sp1(0x2B, 10, 2, 1, 3), lambda r: {3: [vmax(r[1][i], r[2][i]) if i in (0, 2) else r[3][i] for i in L4]}),
         ("vmini", sp1(0x2F, 15, 2, 1, 3), lambda r: {3: [vmin(r[1][i], r[2][i]) for i in L4]}),
         ("vdiv", sp2(0x38, 1 << 2 | 2, 2, 1), lambda r: {"q": div(r[1][2], r[2][1])}),
         ("vdiv", sp2(0x38, 3, 2, 0), lambda r: {"q": div(0x3F800000, r[2][0])}),
         ("vsqrt", sp2(0x39, 2 << 2, 2, 0), lambda r: {"q": sqrt(r[2][2])}),
         ("vrsqrt", sp2(0x3A, 3 << 2 | 1, 2, 1), lambda r: {"q": rsqrt(r[1][1], r[2][3])})]
for k, n in enumerate((0, 4, 12, 15)):
    CASES.append(("vitof%d" % n, sp2(0x10 + k, 15, 3, 1), lambda r, f=itof(n): {3: [f(x) for x in r[1]]}))
    CASES.append(("vftoi%d" % n, sp2(0x14 + k, 7, 1, 1),
                  lambda r, f=ftoi(n): {1: [r[1][0]] + [f(x) for x in r[1][1:]]}))

C = r'''
#include <stdio.h>
#include <stdlib.h>
#include <xmmintrin.h>
#include "%(root)s/runtime/r5900_rt.h"
void rt_fatal(R5900Ctx *c, const char *w, uint32_t pc, uint32_t v) { printf("fatal %%s\n", w); exit(1); }
static void show(R5900Ctx *c) { for (int n = 1; n < 4; n++) for (int i = 0; i < 4; i++) printf("%%u ", c->vu0.vf[n].w[i]);
  for (int i = 0; i < 4; i++) printf("%%u ", c->vu0.acc.w[i]); printf("%%u\n", c->vu0.vi[22]); }
%(funcs)s
static void (*const CASE[])(R5900Ctx *) = {%(names)s};
int main(void) {
  _mm_setcsr(0xFFC0); static R5900Ctx k; unsigned f, a[16];
  while (scanf("%%u", &f) == 1) { for (int i = 0; i < 16; i++) if (scanf("%%u", a + i) != 1) return 2;
    for (int i = 0; i < 12; i++) k.vu0.vf[1 + i / 4].w[i & 3] = a[i];
    for (int i = 0; i < 4; i++) k.vu0.acc.w[i] = a[12 + i];
    k.vu0.vi[22] = 0; k.vu0.vi[4] = 0x0FF; CASE[f](&k); show(&k); }
  /* memory: SQI wraps in 256 quadwords, the partial LQI keeps the other lanes, both count up */
  R5900Reg128 w = k.vu0.vf[1]; k.vu0.vi[4] = 0x1FF; m_sqi(&k); k.vu0.vi[4] = 0xFF; k.vu0.vf[2] = (R5900Reg128){.w = {1, 2, 3, 4}};
  m_lqi(&k); printf("%%d\n", rt_vu0_mem[255].w[3] == w.w[3] && k.vu0.vi[4] == 0x100 && k.vu0.vf[2].w[0] == 1 &&
    k.vu0.vf[2].w[1] == w.w[1] && k.vu0.vf[2].w[2] == w.w[2] && k.vu0.vf[2].w[3] == 4);
  R5900Reg128 h = {.w = {0x80000000u, 0x7FFFFFFFu, 0xFFFF0000u, 5}}; h = mmi_psraw(h, 16);
  printf("%%x %%x %%x %%x\n", h.w[0], h.w[1], h.w[2], h.w[3]); return 0; }
'''


def translate(word, local):
    i = decode(word, 0x1000)
    fn = macro.stmt_loc if local else macro.stmt
    s = fn(i, None, lambda r: "0", lambda r, x: "", lambda m: "0")
    assert s is not None, i.mnem
    if not local:
        return i, s
    names = [("v%d_%d" % (n, k), "c->vu0.vf[%d].w[%d]" % (n, k)) for n in (1, 2, 3) for k in L4]
    names += [("va_%d" % k, "c->vu0.acc.w[%d]" % k) for k in L4]
    return i, "%s %s %s" % (" ".join("uint32_t %s = %s;" % p for p in names), s, " ".join("%s = %s;" % p[::-1] for p in names))


@pytest.mark.parametrize("local", [False, True])
@pytest.mark.parametrize("opt", ["-O0", "-O2"])
def test_against_exact_arithmetic(tmp_path, local, opt):
    funcs = []
    for k, (name, word, _f) in enumerate(CASES):
        i, s = translate(word, local)
        assert i.mnem.split(".")[0] == name
        funcs.append("static void f%d(R5900Ctx *c) { %s }" % (k, s))
    for name, word in (("m_sqi", sp2(0x35, 15, 4, 1)), ("m_lqi", sp2(0x34, 6, 2, 4))):
        funcs.append("static void %s(R5900Ctx *c) { %s }" % (name, translate(word, local)[1]))
    (tmp_path / "t.c").write_text(C % {"root": ROOT, "funcs": "\n".join(funcs),
                                       "names": ", ".join("f%d" % k for k in range(len(CASES)))})
    subprocess.run(["gcc", opt, "-std=gnu11", "-w", "-frounding-math", "-ffp-contract=off", "-fno-strict-aliasing",
                    "-o", str(tmp_path / "t"), str(tmp_path / "t.c"), os.path.join(ROOT, "runtime", "r5900_rt.c"), "-lm"],
                   check=True)
    rng = random.Random(5)
    edge = [0, SIGN, 1, 0x807FFFFF, 0x00800000, FMAX, SIGN | FMAX, 0x7F800000, 0xFFC00000, 0x3F800000, 0xBF800000,
            0x4F000000, 0xCF000000, 0x4EFFFFFF, 0x7FFFFFFF, 0x01000001]
    runs = []
    for k in range(len(CASES)):
        for _ in range(400):
            runs.append((k, [rng.choice(edge) if rng.random() < .3 else rng.getrandbits(32) if rng.random() < .4 else
                             struct.unpack("<I", struct.pack("<f", rng.uniform(-3e4, 3e4)))[0] for _ in range(16)]))
    out = subprocess.run([str(tmp_path / "t")], input="\n".join("%d %s" % (k, " ".join(map(str, a))) for k, a in runs),
                         capture_output=True, text=True, check=True).stdout.splitlines()
    for (k, a), line in zip(runs, out):
        r = {1: a[0:4], 2: a[4:8], 3: a[8:12], "a": a[12:16], "q": 0}
        want = dict(r, **{}) | CASES[k][2](r)
        got = list(map(int, line.split()))
        assert got == want[1] + want[2] + want[3] + want["a"] + [want["q"]], (CASES[k][0], [hex(x) for x in a],
                                                                             [hex(x) for x in got])
    assert out[len(runs)] == "1"
    assert out[len(runs) + 1] == "ffff8000 7fff ffffffff 0"
