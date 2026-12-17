"""velf_pad: Python form of the project's velf_pad shell check (PS2RC-Vita, own code).

vita-elf-create crashes (0xC0000374, no message) when the executable LOAD segment ends less than ~0xF00 bytes before
the RW segment (it appends its tables after the text). Measured: gaps 0x7F4 / 0x5F4 crash,
0xE94 / 0xEF4 / 0xFF4 / 0x1304 pass. check() reads the ELF program headers; if the slack is short, the caller
compiles write_pad()'s .rodata array, relinks with it appended and checks again."""
import struct
from collections import namedtuple

WANT = 0xF00
Status = namedtuple("Status", "slack pad text")


def segments(path):
    with open(path, "rb") as f:
        eh = f.read(52)
        if eh[:4] != b"\x7fELF" or eh[4] != 1 or eh[5] != 1:
            raise ValueError("%s: not a 32-bit little-endian ELF" % path)
        phoff, = struct.unpack_from("<I", eh, 28)
        phentsize, phnum = struct.unpack_from("<HH", eh, 42)
        f.seek(phoff)
        out = []
        for _ in range(phnum):
            p_type, _off, vaddr, _pa, _fsz, memsz, flags, _al = struct.unpack("<8I", f.read(phentsize)[:32])
            out.append((p_type, vaddr, memsz, flags))
        return out


def check(path):
    segs = [s for s in segments(path) if s[0] == 1]          # PT_LOAD
    text = next((s for s in segs if s[3] & 1), None)          # PF_X ("R E")
    data = next((s for s in segs if s[3] & 2), None)          # PF_W ("RW")
    if text is None or data is None:
        raise ValueError("%s: no executable / RW LOAD segment" % path)
    slack = data[1] - (text[1] + text[2])
    if slack >= WANT:
        return Status(slack, 0, "OK slack=0x%X" % slack)
    pad = (slack + 0x100 + 3) & ~3                            # crosses the page: the new slack is about 0xF00
    return Status(slack, pad, "PAD %d (slack was 0x%X)" % (pad, slack))


def write_pad(path, pad):
    with open(path, "w", encoding="ascii", newline="\n") as f:
        f.write("/* velf_pad: %d bytes of .rodata so the text segment leaves >= 0xF00 bytes before the next page */\n"
                "__attribute__((used, aligned(4))) const unsigned char ps2rc_velf_pad[%d] = {1};\n" % (pad, pad))
