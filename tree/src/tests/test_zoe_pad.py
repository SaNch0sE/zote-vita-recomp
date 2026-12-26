"""The Vita controls of Zone of the Enders (tree/vita/zoe/zoe_pad.c, docs/zoe/04-controls.md): zones of the touch panels and sticks."""
import ctypes
import os
import subprocess

import pytest

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "vita", "zoe", "zoe_pad.c")
L3, R3, L2, R2, L1, R1, CROSS = 2, 4, 0x100, 0x200, 0x400, 0x800, 0x4000


class Touch(ctypes.Structure):
    _fields_ = [("n", ctypes.c_int), ("x", ctypes.c_int * 8), ("y", ctypes.c_int * 8)]


class Panel(ctypes.Structure):
    _fields_ = [(k, ctypes.c_int) for k in ("x0", "y0", "x1", "y1")]


FRONT, REAR = Panel(0, 0, 1919, 1087), Panel(0, 108, 1919, 889)      # as the panels report themselves


@pytest.fixture(scope="module")
def lib(tmp_path_factory):
    so = str(tmp_path_factory.mktemp("pad") / "pad.so")
    subprocess.run(["gcc", "-O1", "-Wall", "-Werror", "-shared", "-fPIC", SRC, "-o", so, "-lm"], check=True)
    lib = ctypes.CDLL(so)
    lib.zoe_pad_buttons.restype = ctypes.c_uint16
    lib.zoe_pad_guard.restype = Panel
    return lib


def touches(*at):
    t = Touch(len(at))
    for i, (x, y) in enumerate(at):
        t.x[i], t.y[i] = x, y
    return t


def guard(lib, hardware, panel=REAR):
    return lib.zoe_pad_guard(ctypes.byref(panel), hardware)


def buttons(lib, vita=0, front=(), rear=(), zone=REAR):
    f, b = touches(*front), touches(*rear)
    return lib.zoe_pad_buttons(ctypes.c_uint32(vita), ctypes.byref(f), ctypes.byref(FRONT), ctypes.byref(b), ctypes.byref(zone))


def test_buttons_as_they_are(lib):
    for bit in (1, 8, 0x10, 0x20, 0x40, 0x80, L2, R2, 0x1000, 0x2000, CROSS, 0x8000):
        assert buttons(lib, bit) == bit
    assert buttons(lib, 0x10000 | CROSS, rear=[(960, 500)]) == 0      # the system has them


def test_front(lib):
    for x, y, want in ((0, 0, L1), (639, 1087, L1), (640, 500, 0), (1279, 500, 0), (1280, 0, L3), (1919, 543, L3), (1280, 544, R3), (1919, 1087, R3)):
        assert buttons(lib, front=[(x, y)]) == want, (x, y)


def test_guard(lib):
    oled, slim = 0x00406002, 0x00804000
    for code, want in ((oled, (384, 264, 1535, 733)), (0x00602000, (384, 264, 1535, 733)), (slim, (0, 108, 1919, 889)), (0x00820000, (0, 108, 1919, 889)),
                       (-1, (320, 238, 1599, 759)), (0x00703000, (320, 238, 1599, 759)), (0, (320, 238, 1599, 759))):
        g = guard(lib, code)
        assert (g.x0, g.y0, g.x1, g.y1) == want, hex(code)
        for x, y, on in ((g.x0, g.y0, 1), (g.x1, g.y1, 1), (g.x0 - 1, 500, 0), (g.x1 + 1, 500, 0), (960, g.y0 - 1, 0), (960, g.y1 + 1, 0)):
            assert buttons(lib, rear=[(x, y)], zone=g) == (R1 if on else 0), (hex(code), x, y)
    g = guard(lib, oled, Panel(100, 50, 1099, 449))                   # any panel
    assert (g.x0, g.y0, g.x1, g.y1) == (300, 130, 899, 369)


def test_together(lib):
    assert buttons(lib, R2 | CROSS, front=[(10, 10)], rear=[(5, 500), (960, 500)]) == R2 | CROSS | L1 | R1


def test_sticks(lib):
    def stick(x, y, dead=20):
        s = (ctypes.c_uint8 * 2)(x, y)
        lib.zoe_pad_stick(s, dead)
        return s[0], s[1]
    assert stick(128, 128) == stick(140, 120) == stick(108, 128) == (128, 128)
    assert stick(255, 128) == (255, 128) and stick(128, 255) == (128, 255)
    assert stick(0, 0) == (0, 0) and stick(255, 255) == (255, 255)
    assert stick(0, 128)[0] <= 1
    x = [stick(v, 128)[0] for v in range(256)]
    assert x == sorted(x) and x[149] in (129, 130)                    # slow stays possible, never back
