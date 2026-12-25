"""Function discovery: a switch whose index is already multiplied by 4 (a strength-reduced loop counter)."""
import struct

from ps2rc.analysis.functions import discover_functions
from ps2rc.image import Image, Segment

BASE, TABLE = 0x1000, 0x1100
NOP, RET = 0, 0x03E00008


def image(data):
    return Image("", BASE, 0, [Segment(BASE, len(data), len(data), 5, data)], [])


def program(index_op):
    """lui/addiu v0, table; <index_op>; addu v0, s0, v0; lw v1, 0(v0); jr v1; three cases that return."""
    code = [0x3C020000, 0x24420000 | TABLE, index_op, 0x02021021, 0x8C430000, 0x00600008, NOP]
    cases = []
    for _ in range(3):
        cases.append(BASE + 4 * len(code))
        code += [RET, NOP]
    data = struct.pack("<%dI" % len(code), *code).ljust(TABLE - BASE, b"\0")
    data += struct.pack("<4I", *cases, 0x12345678)
    return image(data), cases


def test_index_already_scaled():
    img, cases = program(0x8FB00010)                        # lw s0, 16(sp): nothing says how it was scaled
    f = discover_functions(img, [(BASE, TABLE)], extra_seeds=[BASE]).functions
    assert list(f) == [BASE]
    assert f[BASE].jump_tables == [(BASE + 20, TABLE, cases)]
    assert not f[BASE].indirect_tail_calls


def test_call_through_a_structure_is_not_a_switch():
    img, _cases = program(0x8FB00010)
    raw = bytearray(img.segments[0].data)
    struct.pack_into("<I", raw, 0, 0x8FA20014)              # lw v0, 20(sp): no constant table
    struct.pack_into("<I", raw, 4, NOP)
    img = image(bytes(raw))
    f = discover_functions(img, [(BASE, TABLE)], extra_seeds=[BASE]).functions
    assert f[BASE].indirect_tail_calls == [BASE + 20] and not f[BASE].jump_tables
