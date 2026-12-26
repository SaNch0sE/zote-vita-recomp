"""VU0 micro programs: MAX / MINI and the stepped data memory accesses (LQI, SQI, LQD, SQD) of vu/micro_gen.py.

The program below is written here; the generated C runs on random and edge-case registers in both register modes, and
the expected state comes from the small model in this file."""
import os
import random
import struct
import subprocess

import pytest

from ps2rc.vu import micro_gen

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
E, I = 1 << 30, 1 << 31
UP_NOP, LO_NOP = 0x000002FF, 0x8000033C
EDGE = [0, 0x80000000, 1, 0x80000001, 0x7FFFFF, 0x3F800000, 0xBF800000, 0x7F7FFFFF, 0xFF7FFFFF, 0x7F800000, 0xFF800000,
        0x7FC00001, 0xFFFFFFFF]
LQI, SQI, LQD, SQD = 52, 53, 54, 55


def upper(fn, dest, fd, fs, ft=0):
    return dest << 21 | ft << 16 | fs << 11 | fd << 6 | fn


def lower(op, dest, ft, fs):
    return 0x40 << 25 | dest << 21 | ft << 16 | fs << 11 | (op >> 2) << 6 | 0x3C | (op & 3)


def key(x):
    """The order MAX / MINI compare in: sign and magnitude, special values included, -0 below +0."""
    return -(x & 0x7FFFFFFF) - 1 if x >> 31 else x


# (upper, lower, model): the model gets vf, vi, mem and returns the writes of one instruction
IMM = 0xC1200000
PROGRAM = [
    (upper(43, 15, 3, 1, 2), LO_NOP, lambda s: s.mm(max, 15, 3, 1, lambda i: s.vf[2][i])),
    (upper(47, 11, 4, 1, 2), LO_NOP, lambda s: s.mm(min, 11, 4, 1, lambda i: s.vf[2][i])),
    (upper(16 + 1, 14, 5, 1, 2), LO_NOP, lambda s: s.mm(max, 14, 5, 1, lambda i: s.vf[2][1])),
    (upper(20 + 3, 7, 6, 1, 0), LO_NOP, lambda s: s.mm(min, 7, 6, 1, lambda i: 0x3F800000)),
    (UP_NOP | I, IMM, lambda s: None),
    (upper(29, 15, 7, 1), lower(SQD, 15, 14, 3), lambda s: (s.store(15, 3, 14, -1), s.mm(max, 15, 7, 1, lambda i: IMM))),
    (upper(31, 15, 8, 2), lower(SQI, 5, 13, 4), lambda s: (s.store(5, 4, 13, 1), s.mm(min, 15, 8, 2, lambda i: IMM))),
    (UP_NOP, lower(SQD, 15, 14, 0), lambda s: s.store(15, 0, 14, -1)),
    (UP_NOP, lower(LQI, 15, 9, 14), lambda s: s.load(15, 9, 14, 1)),
    (UP_NOP, lower(LQI, 10, 10, 14), lambda s: s.load(10, 10, 14, 1)),
    (UP_NOP, lower(LQD, 15, 11, 13), lambda s: s.load(15, 11, 13, -1)),
    (upper(43, 15, 12, 9, 10), lower(LQI, 15, 0, 13), lambda s: (s.load(15, 0, 13, 1),
                                                                s.mm(max, 15, 12, 9, lambda i: s.vf[10][i]))),
    (UP_NOP | E, LO_NOP, lambda s: None),
    (upper(43, 15, 0, 1, 2), LO_NOP, lambda s: None),
]


class State:
    def __init__(self, rng):
        w = lambda: rng.choice(EDGE) if rng.random() < 0.4 else rng.getrandbits(32)
        self.vf = [[w() for _ in range(4)] for _ in range(32)]
        self.vf[0] = [0, 0, 0, 0x3F800000]
        self.vi = [0] * 16
        self.vi[14], self.vi[13] = rng.choice([2, 100, 256, 0x800 + 9]), rng.choice([0, 40, 254, 255])
        self.mem = [[w() for _ in range(4)] for _ in range(256)]

    def words(self):
        return [x for r in self.vf for x in r] + self.vi + [x for q in self.mem for x in q]

    def put(self, dest, reg, row):
        if reg:
            for i in range(4):
                if dest & (8 >> i):
                    self.vf[reg][i] = row[i]

    def mm(self, fn, dest, fd, fs, other):
        self.put(dest, fd, [fn(self.vf[fs][i], other(i), key=key) for i in range(4)])

    def quad(self, a, step):
        if step < 0:
            self.vi[a] = (self.vi[a] - 1) & 0xFFFF
        q = self.mem[self.vi[a] & 0xFF]
        if step > 0:
            self.vi[a] = (self.vi[a] + 1) & 0xFFFF
        return q

    def store(self, dest, fs, a, step):
        q = self.quad(a, step)
        for i in range(4):
            if dest & (8 >> i):
                q[i] = self.vf[fs][i]

    def load(self, dest, ft, a, step):
        self.put(dest, ft, self.quad(a, step))


MAIN = r"""
#include <stdio.h>
#include <xmmintrin.h>
int prog(R5900Ctx *c, uint32_t addr);
void rt_fatal(R5900Ctx *c, const char *w, uint32_t pc, uint32_t v) { (void)c; fprintf(stderr, "%s %x %x\n", w, pc, v); exit(3); }
static R5900Reg128 mem[256];
R5900Reg128 *rt_vu0_mem = mem;
int main(void)
{
    static R5900Ctx c;
    uint32_t vi[16];
    _mm_setcsr(0xFFC0);
    while (fread(c.vu0.vf, 16, 32, stdin) == 32) {
        if (fread(vi, 4, 16, stdin) != 16 || fread(mem, 16, 256, stdin) != 256) return 2;
        for (int i = 0; i < 16; i++) c.vu0.vi[i] = vi[i];
        if (prog(&c, 0)) return 4;
        for (int i = 0; i < 16; i++) vi[i] = c.vu0.vi[i];
        fwrite(c.vu0.vf, 16, 32, stdout); fwrite(vi, 4, 16, stdout); fwrite(mem, 16, 256, stdout);
    }
    return 0;
}
"""


@pytest.mark.parametrize("mode, levers", [("memory", {}), ("locals", {}), ("memory", {"quad": True, "ext": True})])
def test_max_mini_and_data_memory(tmp_path, mode, levers):
    code = b"".join(struct.pack("<2I", lo, up) for up, lo, _ in PROGRAM)
    src, _ = micro_gen.translate(code, [0], "prog", mode, **levers)
    (tmp_path / "t.c").write_text("#include <stdlib.h>\n" + src + MAIN)
    subprocess.run(["gcc", "-O2", "-ffp-contract=off", "-fno-strict-aliasing", "-w", "-I", os.path.join(ROOT, "runtime"),
                    "-o", str(tmp_path / "t"), str(tmp_path / "t.c"), "-lm"], check=True)
    rng = random.Random(5)
    states = [State(rng) for _ in range(400)]
    data = b"".join(struct.pack("<1168I", *s.words()) for s in states)
    out = subprocess.run([str(tmp_path / "t")], input=data, stdout=subprocess.PIPE, check=True).stdout
    assert len(out) == len(data)
    for k, s in enumerate(states):
        for _, _, model in PROGRAM:
            model(s)
        got = struct.unpack_from("<1168I", out, 4672 * k)
        bad = [(i, hex(g), hex(w)) for i, (g, w) in enumerate(zip(got, s.words())) if g != w]
        assert not bad, (k, bad[:6])


def product(last, m0=8, v0=4):
    """A 4x4 product as games write it; the last row goes to VF[last]."""
    words = []
    for k in range(4):
        for i, w in enumerate((15 << 21 | v0 + k << 16 | m0 << 11 | 0x1BC, 15 << 21 | v0 + k << 16 | m0 + 1 << 11 | 0xBD,
                               15 << 21 | v0 + k << 16 | m0 + 2 << 11 | 0xBE,
                               15 << 21 | v0 + k << 16 | m0 + 3 << 11 | (last if k == 3 else 16 + k) << 6 | 0x0B)):
            words.append((w | (E if k == 3 and i == 2 else 0), LO_NOP))
    return b"".join(struct.pack("<2I", lo, up) for up, lo in words)


@pytest.mark.parametrize("last", [19, 11])
def test_matrix_product(tmp_path, last):
    """Lever mat gives the bits of the plain translation, for ordinary numbers and for those the guard sends elsewhere."""
    out = []
    rng = random.Random(7)
    states = [State(rng) for _ in range(300)]
    for s in states[:200]:
        for q in s.vf[1:]:
            q[:] = [rng.getrandbits(23) | rng.randrange(100, 150) << 23 | rng.getrandbits(1) << 31 for _ in range(4)]
    data = b"".join(struct.pack("<1168I", *s.words()) for s in states)
    for n, levers in enumerate(({}, {"guard": "memory", "quad": True, "nomac": True, "mat": True})):
        src, _ = micro_gen.translate(product(last), [0], "prog", **levers)
        assert ("mg_mat4(t," in src) == bool(n)
        (tmp_path / "t.c").write_text("#include <stdlib.h>\n" + src + MAIN)
        subprocess.run(["gcc", "-O2", "-frounding-math", "-ffp-contract=off", "-fno-strict-aliasing", "-w", "-I",
                        os.path.join(ROOT, "runtime"), "-o", str(tmp_path / "t"), str(tmp_path / "t.c"), "-lm"], check=True)
        out.append(subprocess.run([str(tmp_path / "t")], input=data, stdout=subprocess.PIPE, check=True).stdout)
    assert len(out[0]) == len(data) and out[0] == out[1] != data


def test_vu1_registers_are_refused_at_run_time(tmp_path):
    src, _ = micro_gen.translate(struct.pack("<4I", lower(LQI, 15, 1, 2), UP_NOP | E, LO_NOP, UP_NOP), [0], "prog")
    assert "mg_mem(c, 0x0u, vi2)" in src and "0x400u" in src
